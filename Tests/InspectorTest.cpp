#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include <doctest/doctest.h>

#include "App/Node/BlenderInstall.h"
#include "App/Node/Sandbox.h"
#include "Server/Inspect/BlendInspection.h"
#include "Server/Inspect/Report.h"

using namespace Rendavia;
using namespace Rendavia::Server;

namespace {

const std::filesystem::path scenes = std::filesystem::path(__FILE__).parent_path() / "Scenes";

//! The data folder of a node that installed Blender; the app keeps it in its folder of the user.
std::filesystem::path dataFolder() {
    const char* value = std::getenv("RENDAVIA_DATA_FOLDER");
    return value ? value : std::filesystem::path(std::getenv("HOME")) / ".local/share/dev.marcelk.rendavia";
}

std::string readText(const std::filesystem::path& path) {
    std::ifstream file(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(file), {}};
}

//! Runs inspect.py after paths.py in the Blender of a node, in its sandbox, and gives the report line without its marker.
std::string inspect(const std::filesystem::path& folder, const std::filesystem::path& project, const std::string& blendPath) {
    const Node::BlenderInstall blender(dataFolder());
    CHECK_MESSAGE(blender.isInstalled(), "Install Blender with the app, or set RENDAVIA_DATA_FOLDER to the data folder of a node");
    if (!blender.isInstalled())
        return {};
    const std::filesystem::path script = folder / "inspect.py";
    std::filesystem::copy_file(scenes.parent_path().parent_path() / "Blender/inspect.py", script, std::filesystem::copy_options::overwrite_existing);
    const std::vector<std::string> arguments{"-b",
                                             "--factory-startup",
                                             "--disable-autoexec",
                                             (project / blendPath).string(),
                                             "--python-expr",
                                             readText(scenes.parent_path().parent_path() / "Blender/paths.py"),
                                             "--python",
                                             script.string()};
    const auto command = blender.command(arguments, folder, project, 4096, std::nullopt);
    CHECK(command);
    if (!command)
        return {};
    constexpr std::string_view marker = "RENDAVIA_REPORT ";
    std::string report;
    Node::Sandbox sandbox;
    const auto status = sandbox.run(*command, [&](std::string_view line) {
        if (line.starts_with(marker))
            report = line.substr(marker.size());
    });
    CHECK(status);
    CHECK(status.value_or(1) == 0);
    //! inspect.py names a file above the project by its real path, and the blend reader puts the folder of the project at /job/.
    const std::string parent = project.parent_path().string() + "/";
    for (std::size_t at = report.find(parent); at != std::string::npos; at = report.find(parent, at))
        report.replace(at, parent.size(), "/job/");
    return report;
}

InspectInput project(const std::filesystem::path& folder, std::string blendPath) {
    InspectInput input{.blendPath = std::move(blendPath), .files = {}};
    for (const auto& entry : std::filesystem::recursive_directory_iterator(folder))
        if (entry.is_regular_file())
            input.files.emplace(std::filesystem::relative(entry.path(), folder).generic_string(), entry.path());
    return input;
}

std::expected<InspectReport, RmlKit::Core::Error> read(const std::filesystem::path& folder, std::string blendPath, BlendLimits limits = {}) {
    return inspectBlend(project(folder, std::move(blendPath)), limits);
}

std::vector<std::string> missingPaths(const InspectReport& report) {
    std::vector<std::string> paths;
    for (const MissingPath& missing : report.missing)
        paths.push_back(missing.path + (missing.absolute ? " absolute" : "") + (missing.outsideProject ? " outside" : ""));
    std::ranges::sort(paths);
    return paths;
}

}

TEST_CASE("the blend reader gives the scene and the files that the scene needs and the project lacks") {
    const auto report = read(scenes / "Linked", "main.blend");
    CHECK(report);
    if (!report)
        return;
    CHECK(report->blendPath == "main.blend");
    CHECK(report->engine == Engine::Cycles);
    CHECK(report->frameStart == 3);
    CHECK(report->frameEnd == 7);
    CHECK(report->frameStep == 2);
    CHECK(report->width == 1920);
    CHECK(report->height == 1080);
    CHECK(report->outputFormat == "PNG");
    CHECK(!report->video);
    //! The present, packed, generated, bundled and found files are not listed, and neither is the image that the library has but the scene does not use.
    const std::vector<std::string> expected{"/job/outside/o.png outside",
                                            "C:/Users/someone/nothing.png absolute outside",
                                            "clip/c_0001.png",
                                            "font/f.ttf",
                                            "lib/libtex.png",
                                            "lib2/img2.png",
                                            "movie/clip.mp4",
                                            "seqm/f_0001.png",
                                            "snd/a.wav",
                                            "tex/missing.png",
                                            "udim/t.1002.png",
                                            "udim/t.1011.png",
                                            "vdb/v_0002.vdb",
                                            "vdb/v_0004.vdb",
                                            "vdb2/w_006.vdb",
                                            "vdb2/w_008.vdb"};
    CHECK(missingPaths(*report) == expected);
}

TEST_CASE("the blend reader names the output format and knows a video") {
    const auto video = read(scenes / "Formats", "VIDEO.blend");
    CHECK(video);
    if (!video)
        return;
    CHECK(video->outputFormat == "FFMPEG");
    CHECK(video->video);
    const auto avif = read(scenes / "Formats", "AVIF.blend");
    CHECK(avif);
    if (!avif)
        return;
    CHECK(avif->outputFormat == "AVIF");
    CHECK(avif->engine == Engine::Cycles);
    CHECK(avif->width == 633);
    const auto layers = read(scenes / "Formats", "MULTI_LAYER_IMAGE.blend");
    CHECK(layers);
    if (!layers)
        return;
    CHECK(layers->outputFormat == "OPEN_EXR_MULTILAYER");
    CHECK(!layers->video);
}

TEST_CASE("the blend reader stops at its limits and at files that are not blend files") {
    BlendLimits late;
    late.deadline = std::chrono::steady_clock::now() - std::chrono::seconds(1);
    CHECK(read(scenes / "Linked", "main.blend", late).error().code == "blend-slow");
    BlendLimits small;
    small.maxKeptBytes = 1024;
    CHECK(read(scenes / "Linked", "main.blend", small).error().code == "blend-large");
    BlendLimits short_;
    short_.maxBytes = 4096;
    CHECK(read(scenes / "Linked", "main.blend", short_).error().code == "blend-large");

    const std::filesystem::path folder = std::filesystem::temp_directory_path() / "RendaviaBlendReaderTest";
    std::filesystem::remove_all(folder);
    std::filesystem::create_directories(folder);
    std::ofstream(folder / "text.blend") << "not a blend file";
    CHECK(read(folder, "text.blend").error().code == "blend-format");
    std::ifstream source(scenes / "Cycles.blend", std::ios::binary);
    std::string bytes((std::istreambuf_iterator<char>(source)), std::istreambuf_iterator<char>());
    std::ofstream(folder / "cut.blend", std::ios::binary) << bytes.substr(0, bytes.size() / 2);
    CHECK(!read(folder, "cut.blend"));
    CHECK(read(folder, "absent.blend").error().code == "blend-missing");
    std::filesystem::remove_all(folder);
}

TEST_CASE("the blend reader gives the same report as inspect.py in Blender" * doctest::test_suite("blender")) {
    const std::pair<std::filesystem::path, std::string> cases[] = {
        {scenes / "Linked", "main.blend"}, {scenes, "Cycles.blend"}, {scenes, "MissingVdb/MissingVdb.blend"}, {scenes / "Formats", "VIDEO.blend"}};
    //! Blender writes only its own folder, so it reads a copy of the scenes there.
    const std::filesystem::path copy = std::filesystem::temp_directory_path() / "RendaviaInspectorTest";
    std::filesystem::remove_all(copy);
    std::filesystem::copy(scenes, copy, std::filesystem::copy_options::recursive);
    for (const auto& [folder, blendPath] : cases) {
        CAPTURE(blendPath);
        const std::filesystem::path copied = folder == scenes ? copy : copy / std::filesystem::relative(folder, scenes);
        const auto blender = readReport(inspect(copy, copied, blendPath));
        const auto inspected = read(copied, blendPath);
        CHECK(blender);
        CHECK(inspected);
        if (!blender || !inspected)
            continue;
        CHECK(inspected->blendPath == blender->blendPath);
        CHECK(inspected->engine == blender->engine);
        CHECK(inspected->frameStart == blender->frameStart);
        CHECK(inspected->frameEnd == blender->frameEnd);
        CHECK(inspected->frameStep == blender->frameStep);
        CHECK(inspected->width == blender->width);
        CHECK(inspected->height == blender->height);
        CHECK(inspected->outputFormat == blender->outputFormat);
        CHECK(inspected->video == blender->video);
        CHECK(missingPaths(*inspected) == missingPaths(*blender));
    }
    std::filesystem::remove_all(copy);
}

TEST_CASE("readReport reads enums as strings and refuses unknown fields") {
    const auto report = readReport(
        R"({"blendPath":"a.blend","engine":"NoorRay","frameStart":1,"frameEnd":4,"frameStep":1,"width":8,"height":8,"outputFormat":"PNG","video":false,"missing":[{"path":"/x.vdb","absolute":true,"outsideProject":true}]})");
    CHECK(report);
    if (!report)
        return;
    CHECK(report->engine == Engine::NoorRay);
    CHECK(report->frameEnd == 4);
    CHECK(report->missing.front().absolute);
    CHECK(!readReport(R"({"engine":"Unknown"})"));
    CHECK(!readReport(R"({"extra":1})"));
}
