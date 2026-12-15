#include <algorithm>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include <doctest/doctest.h>

#include "App/Node/BlenderInstall.h"
#include "App/Node/Sandbox.h"

using namespace Rendavia;

namespace {

const std::filesystem::path scenes = std::filesystem::path(__FILE__).parent_path().parent_path() / "Scenes";
const std::filesystem::path blenderScripts = scenes.parent_path().parent_path() / "Blender";

//! The data folder of the app, where a node installs Blender.
std::filesystem::path dataFolder() {
    if (const char* value = std::getenv("RENDAVIA_DATA_FOLDER"))
        return value;
#if PLATFORM_WINDOWS
    return std::filesystem::path(std::getenv("APPDATA")) / "dev.marcelk.rendavia";
#else
    return std::filesystem::path(std::getenv("HOME")) / ".local/share/dev.marcelk.rendavia";
#endif
}

std::string readText(const std::filesystem::path& path) {
    std::ifstream file(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(file), {}};
}

}

namespace {

struct Listed {
    std::vector<Node::Gpu> gpus;
    std::string log;
};

Listed listGpus(const Node::BlenderInstall& blender, const std::filesystem::path& folder, std::optional<Node::Gpu> only) {
    Listed listed;
    std::filesystem::remove_all(folder);
    const auto command = blender.command(Node::deviceArguments(readText(blenderScripts / "devices.py")), folder, folder, 8192, std::move(only));
    CHECK(command);
    if (!command)
        return listed;
    Node::Sandbox sandbox;
    const auto status = sandbox.run(*command, [&](std::string_view line) {
        listed.log += std::string(line) + "\n";
        if (auto gpu = Node::parseDeviceLine(line))
            listed.gpus.push_back(std::move(*gpu));
    });
    CHECK(status);
    CHECK_MESSAGE(status.value_or(1) == 0, listed.log);
    std::filesystem::remove_all(folder);
    return listed;
}

}

TEST_CASE("a node installs the pinned Blender with NoorRay and finds the GPU in the sandbox" * doctest::test_suite("blender-install")) {
    const Node::BlenderInstall blender(dataFolder());
    if (!blender.isInstalled()) {
        const auto installed = blender.install([](std::string_view) {}, {});
        CHECK_MESSAGE(installed, (installed ? std::string() : installed.error().message));
        if (!installed)
            return;
    }
    CHECK(blender.isInstalled());
    CHECK(std::filesystem::exists(blender.getRoot() / "blender/5.3/extensions/system/noorray_blender"));
    const std::filesystem::path folder = std::filesystem::temp_directory_path() / "RendaviaDeviceTest";
    const Listed all = listGpus(blender, folder, std::nullopt);
    CHECK_MESSAGE(!all.gpus.empty(), all.log);
    for (const Node::Gpu& gpu : all.gpus) {
        MESSAGE(static_cast<int>(gpu.device), " ", gpu.index, " ", gpu.location, " ", gpu.name);
        const Listed only = listGpus(blender, folder, gpu);
        CHECK_MESSAGE(only.gpus.size() == 1, only.log);
        if (only.gpus.size() == 1)
            CHECK(only.gpus.front().location == gpu.location);
    }
}

namespace {

struct Rendered {
    int status = -1;
    std::string log;
};

Rendered runBlender(const Node::BlenderInstall& blender, const std::vector<std::string>& arguments, const std::filesystem::path& folder,
                    const std::filesystem::path& project, const Node::Gpu& gpu) {
    Rendered rendered;
    const auto command = blender.command(arguments, folder, project, 16384, gpu);
    CHECK(command);
    if (!command)
        return rendered;
    Node::Sandbox sandbox;
    const auto status = sandbox.run(*command, [&](std::string_view line) {
        rendered.log += std::string(line) + "\n";
    });
    CHECK(status);
    rendered.status = status.value_or(-1);
    return rendered;
}

}

TEST_CASE("a node renders a frame with Cycles on each GPU and with NoorRay on each RTX GPU in the sandbox" * doctest::test_suite("blender")) {
    const Node::BlenderInstall blender(dataFolder());
    CHECK(blender.isInstalled());
    if (!blender.isInstalled())
        return;
    const Listed listed = listGpus(blender, std::filesystem::temp_directory_path() / "RendaviaRenderDevices", std::nullopt);
    CHECK_MESSAGE(!listed.gpus.empty(), listed.log);
    const std::filesystem::path folder = std::filesystem::temp_directory_path() / "RendaviaRenderTest";
    const std::string paths = readText(blenderScripts / "paths.py");
    for (const Node::Gpu& gpu : listed.gpus) {
        CAPTURE(gpu.name);
        std::filesystem::remove_all(folder);
        std::filesystem::create_directories(folder / "project");
        std::filesystem::create_directories(folder / "out");
        std::filesystem::copy_file(scenes / "Cycles.blend", folder / "project/Cycles.blend");

        const Node::RenderRequest cycles{
            .project = folder / "project", .output = folder / "out", .blendPath = "Cycles.blend", .startFrame = 1, .endFrame = 1, .device = gpu.device};
        const Rendered first = runBlender(blender, Node::renderArguments(cycles, paths), folder, cycles.project, gpu);
        CHECK_MESSAGE(first.status == 0, first.log);
        CHECK_MESSAGE(first.log.find("Saved: '") != std::string::npos, first.log);
        if (gpu.device == Device::Optix)
            CHECK_MESSAGE(first.log.find("OptiX") != std::string::npos, first.log);
        if (gpu.device != Device::Optix)
            continue;

        const std::string makeNoorRay = "import bpy\nscene = bpy.context.scene\nscene.render.engine = 'NOORRAY'\nscene.render.resolution_percentage = 25\n"
                                        "bpy.ops.wm.save_as_mainfile(filepath='"
                                        + (folder / "project/NoorRay.blend").generic_string() + "')\n";
        const Rendered made = runBlender(blender,
                                         {"-b", "--factory-startup", "--addons", "bl_ext.system.noorray_blender",
                                          (folder / "project/Cycles.blend").generic_string(), "--python-expr", makeNoorRay},
                                         folder, cycles.project, gpu);
        CHECK_MESSAGE(made.status == 0, made.log);
        const Node::RenderRequest noorray{
            .project = folder / "project", .output = folder / "out", .blendPath = "NoorRay.blend", .startFrame = 1, .endFrame = 1, .device = gpu.device};
        const Rendered second = runBlender(blender, Node::renderArguments(noorray, paths), folder, noorray.project, gpu);
        CHECK_MESSAGE(second.status == 0, second.log);
        CHECK_MESSAGE(second.log.find("Saved: '") != std::string::npos, second.log);
    }
    std::filesystem::remove_all(folder);
}
