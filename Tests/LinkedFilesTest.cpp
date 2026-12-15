#include <algorithm>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include <doctest/doctest.h>

#include "App/Views/LinkedFiles.h"

using Rendavia::MissingPath;
using Rendavia::App::findLinkedFiles;
using Rendavia::App::LinkedFile;

namespace {

void touch(const std::filesystem::path& path) {
    std::filesystem::create_directories(path.parent_path());
    std::ofstream(path) << "x";
}

std::vector<std::string> paths(const std::vector<LinkedFile>& files) {
    std::vector<std::string> result;
    for (const LinkedFile& file : files)
        result.push_back(file.path);
    std::ranges::sort(result);
    return result;
}

struct Folder {
    std::filesystem::path root = std::filesystem::temp_directory_path() / ("rendavia-linked-" + std::to_string(std::rand()));
    Folder() { std::filesystem::remove_all(root); }
    ~Folder() { std::filesystem::remove_all(root); }
};

const auto never = [] {
    return false;
};

}

TEST_CASE("linked files are found at their place, then by the end of their path, and under linked/ when outside the project") {
    Folder folder;
    const std::filesystem::path project = folder.root / "Shots" / "A";
    touch(project / "scene.blend");
    touch(project / "tex" / "wood.png");
    touch(project / "old" / "maps" / "Stone.PNG");
    touch(folder.root / "Shots" / "shared" / "sky.hdr");
    touch(folder.root / "elsewhere" / "rock.png");
    touch(project / "a" / "dup.png");
    touch(project / "b" / "dup.png");
    const std::vector<MissingPath> missing{
        {.path = "tex/wood.png"},
        {.path = "maps/stone.png"},
        {.path = "/job/shared/sky.hdr", .outsideProject = true},
        {.path = "C:\\Users\\m\\textures\\rock.png", .absolute = true, .outsideProject = true},
        {.path = "dup.png"},
        {.path = "gone.png"},
        {.path = "tex/taken.png"},
    };
    const std::vector<std::filesystem::path> search{folder.root / "elsewhere"};
    const auto found = findLinkedFiles(missing, project, search, {"tex/taken.png"}, never);
    CHECK(paths(found) == std::vector<std::string>{"linked/Users/m/textures/rock.png", "linked/shared/sky.hdr", "maps/stone.png", "tex/wood.png"});
    for (const LinkedFile& file : found)
        CHECK(std::filesystem::is_regular_file(file.local));
}

TEST_CASE("a frame of a sequence brings the other frames beside it") {
    Folder folder;
    const std::filesystem::path project = folder.root / "p";
    for (const char* name : {"smoke_0001.vdb", "smoke_0002.vdb", "smoke_0003.vdb", "smoke_01.vdb", "fire_0001.vdb"})
        touch(project / "cache" / name);
    touch(project / "tex" / "wood_2.png");
    touch(project / "tex" / "wood_3.png");
    const auto found = findLinkedFiles({{.path = "cache/smoke_0002.vdb"}, {.path = "tex/wood_2.png"}}, project, {}, {}, never);
    CHECK(paths(found) == std::vector<std::string>{"cache/smoke_0001.vdb", "cache/smoke_0002.vdb", "cache/smoke_0003.vdb", "tex/wood_2.png"});
}

TEST_CASE("a job that needs a fix finds a sequence in a chosen folder, also when the named frame is not there") {
    Folder folder;
    const std::filesystem::path chosen = folder.root / "Renders";
    for (const char* name : {"frame_0005.png", "frame_0006.png", "frame_0007.png"})
        touch(chosen / "seq" / name);
    for (const char* name : {"dust_0001.png", "dust_0002.png"}) {
        touch(chosen / "a" / "dust" / name);
        touch(chosen / "b" / "dust" / name);
    }
    touch(chosen / "clouds" / "sky_001.png");
    const std::vector<MissingPath> missing{
        {.path = "seq/frame_0001.png"},
        {.path = "/job/clouds/sky_001.png", .outsideProject = true},
        {.path = "dust/dust_0009.png"},
    };
    const std::vector<std::filesystem::path> search{chosen};
    const auto found = findLinkedFiles(missing, {}, search, {"seq/frame_0006.png"}, never);
    CHECK(paths(found) == std::vector<std::string>{"linked/clouds/sky_001.png", "seq/frame_0005.png", "seq/frame_0007.png"});
}
