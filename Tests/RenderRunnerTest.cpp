#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include <doctest/doctest.h>

#if defined(__linux__)
#include <sys/stat.h>
#endif

#include "App/Node/BlenderInstall.h"
#include "App/Node/BlobCache.h"
#include "App/Node/Progress.h"
#include "App/Node/Workspace.h"

using namespace Rendavia;
using namespace Rendavia::Node;

namespace {

void writeFile(const std::filesystem::path& path, std::string_view text) {
    std::filesystem::create_directories(path.parent_path());
    std::ofstream(path, std::ios::binary) << text;
}

class TemporaryFolder final {
public:
    TemporaryFolder()
        : path(std::filesystem::temp_directory_path() / ("rendavia-runner-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()))) {
        std::filesystem::create_directories(path);
    }
    ~TemporaryFolder() { std::filesystem::remove_all(path); }

    std::filesystem::path path;
};

}

TEST_CASE("progress markers are found inside timestamped Blender lines") {
    const ProgressLine sample = parseProgressLine("00:02.478  render | Fra: 7 | Mem: 120M | Scene, ViewLayer | Sample 4/16");
    CHECK(sample.frame == 7);
    CHECK(!sample.saved);

    const ProgressLine saved = parseProgressLine("00:02.611  render | Saved: '/job/out/shot_0007.png'");
    CHECK(saved.saved == "/job/out/shot_0007.png");
    CHECK(!saved.frame);

    const ProgressLine compact = parseProgressLine("Fra:12 Mem:10.00M | Time:00:01.00 | Sample 16/16");
    CHECK(compact.frame == 12);

    const ProgressLine other = parseProgressLine("00:00.010  Read blend: '/job/project/scene.blend'");
    CHECK(!other.frame);
    CHECK(!other.saved);
}

TEST_CASE("the device line of Blender gives the device, the number, the memory, the PCI location and the name of a GPU") {
    const auto nvidia = parseDeviceLine("Rendavia device: OPTIX 1 25314721792 0000:28:00 NVIDIA GeForce RTX 3090");
    CHECK(nvidia == Gpu{.location = "0000:28:00", .name = "NVIDIA GeForce RTX 3090", .device = Device::Optix, .index = 1, .memoryBytes = 25314721792});
    const auto amd = parseDeviceLine("Rendavia device: HIP 0 8573157376 0000:27:00 AMD Radeon RX 5700 XT");
    CHECK(amd == Gpu{.location = "0000:27:00", .name = "AMD Radeon RX 5700 XT", .device = Device::Hip, .index = 0, .memoryBytes = 8573157376});
    CHECK(parseDeviceLine("Rendavia device: CUDA 2 4294967296 0000:29:00 NVIDIA GeForce GTX 980")->device == Device::Cuda);
    CHECK_FALSE(parseDeviceLine("Rendavia device: METAL 0 25314721792 0000:28:00 NVIDIA GeForce RTX 3090"));
    CHECK_FALSE(parseDeviceLine("Rendavia device: OPTIX x 25314721792 0000:28:00 NVIDIA GeForce RTX 3090"));
    CHECK_FALSE(parseDeviceLine("Rendavia device: OPTIX 0 25314721792 0000:28:00"));
    CHECK_FALSE(parseDeviceLine("Rendavia device: 0 25314721792 0000:28:00 NVIDIA GeForce RTX 3090"));
    CHECK_FALSE(parseDeviceLine("Fra:1 Mem:12M"));
}

TEST_CASE("workspace copies blobs and finds new and changed files") {
    TemporaryFolder temporary;
    const std::filesystem::path blobs = temporary.path / "cache";
    const std::string sceneHash(64, 'a');
    const std::string toolHash(64, 'b');
    writeFile(blobPath(blobs, sceneHash), "scene");
    writeFile(blobPath(blobs, toolHash), "tool");
    const std::vector<FileEntry> files{{.path = "scene.blend", .hash = sceneHash, .size = 5},
                                       {.path = "tex/same.blend", .hash = sceneHash, .size = 5},
                                       {.path = "bin/tool", .hash = toolHash, .size = 4, .executable = true}};
    {
        Workspace workspace(temporary.path / "work");
        const auto filled = workspace.fill(files, blobs);
        CHECK(filled.has_value());
        if (!filled)
            return;
        CHECK(std::filesystem::file_size(workspace.getProject() / "tex/same.blend") == 5);
        CHECK((std::filesystem::status(workspace.getProject() / "bin/tool").permissions() & std::filesystem::perms::owner_exec)
              != std::filesystem::perms::none);
        CHECK((std::filesystem::status(workspace.getProject() / "scene.blend").permissions() & std::filesystem::perms::owner_exec)
              == std::filesystem::perms::none);
        CHECK(std::filesystem::is_directory(workspace.getOutput()));

        CHECK(workspace.changedFiles().value_or(std::vector<std::string>{"failed"}).empty());

        writeFile(workspace.getProject() / "cache/bake.vdb", "new");
        writeFile(workspace.getProject() / "scene.blend", "scene and more");
        const auto touched = workspace.getProject() / "bin/tool";
        std::filesystem::last_write_time(touched, std::filesystem::last_write_time(touched) + std::chrono::seconds(5));
        std::filesystem::create_symlink("/etc/hostname", workspace.getProject() / "link");

        CHECK(workspace.changedFiles().value_or(std::vector<std::string>{}) == std::vector<std::string>{"bin/tool", "cache/bake.vdb", "scene.blend"});
    }
    CHECK(!std::filesystem::exists(temporary.path / "work"));
}

TEST_CASE("workspace refuses paths outside the project") {
    TemporaryFolder temporary;
    Workspace workspace(temporary.path / "work");
    const std::vector<FileEntry> files{{.path = "../escape", .hash = std::string(64, 'a'), .size = 1}};
    CHECK(!workspace.fill(files, temporary.path / "cache"));
    CHECK(!isSafeRelative("/etc/passwd"));
    CHECK(isSafeRelative("a/b.png"));
}

TEST_CASE("a contained copy takes a regular file and refuses links and other files") {
    TemporaryFolder folder;
    const std::filesystem::path root = folder.path / "out";
    const std::filesystem::path secret = folder.path / "home" / "key";
    writeFile(root / "frame.png", "frame");
    writeFile(secret, "secret");
    std::filesystem::create_directory_symlink(folder.path / "home", root / "home");
    std::filesystem::create_symlink(secret, root / "key");
    CHECK(copyContained(root, "frame.png", folder.path / "staged" / "frame.png"));
    std::ifstream copied(folder.path / "staged" / "frame.png");
    std::string text;
    copied >> text;
    CHECK(text == "frame");
    CHECK_FALSE(copyContained(root, "home/key", folder.path / "staged" / "a"));
    CHECK_FALSE(copyContained(root, "key", folder.path / "staged" / "b"));
    CHECK_FALSE(copyContained(root, "../home/key", folder.path / "staged" / "c"));
#if defined(__linux__)
    CHECK(::mkfifo((root / "pipe").c_str(), 0600) == 0);
    CHECK_FALSE(copyContained(root, "pipe", folder.path / "staged" / "d"));
#endif
    CHECK_FALSE(std::filesystem::exists(folder.path / "staged" / "a"));
}
