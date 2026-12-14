#include "App/Node/SelfTest.h"

#include <array>
#include <format>
#include <fstream>
#include <system_error>

#include "RmlKit/UI/Backend/EmbeddedResources.h"
#include "RmlKit/Core/Utf8Path.h"

namespace Rendavia::Node {

namespace {

namespace fs = std::filesystem;
using RmlKit::Core::Error;
using RmlKit::Core::fail;

constexpr std::string_view containerName = "rendavia-self-test";

constexpr std::array candidates{
    Capability{Engine::Cycles, Device::Optix}, Capability{Engine::Cycles, Device::Cuda},   Capability{Engine::Cycles, Device::Cpu},
    Capability{Engine::Eevee, Device::Optix},  Capability{Engine::NoorRay, Device::Optix},
};

std::string_view sceneName(Engine engine) {
    switch (engine) {
    case Engine::Cycles:
        return "Cycles";
    case Engine::Eevee:
        return "Eevee";
    case Engine::NoorRay:
        return "NoorRay";
    case Engine::Workbench:
    case Engine::Other:
        break;
    }
    std::unreachable();
}

std::string_view deviceName(Device device) {
    switch (device) {
    case Device::Optix:
        return "OptiX";
    case Device::Cuda:
        return "CUDA";
    case Device::Hip:
        return "HIP";
    case Device::Cpu:
        return "CPU";
    }
    std::unreachable();
}

std::expected<void, Error> resetFolder(const fs::path& folder) {
    std::error_code error;
    fs::remove_all(folder, error);
    if (!error)
        fs::create_directories(folder, error);
    if (error)
        return fail("self-test-folder", std::format("{} cannot be made: {}", RmlKit::Core::utf8(folder), error.message()));
    return {};
}

std::expected<void, Error> writeScenes(const fs::path& project) {
    if (auto reset = resetFolder(project); !reset)
        return reset;
    for (const std::string& scene : RmlKit::UI::EmbeddedResources::files("SelfTest")) {
        const fs::path file = project / scene;
        std::ofstream stream(file, std::ios::binary);
        const std::string_view bytes = RmlKit::UI::EmbeddedResources::read("SelfTest/" + scene);
        if (!stream.write(bytes.data(), static_cast<std::streamsize>(bytes.size())))
            return fail("self-test-scenes", std::format("The self-test scene {} cannot be written", RmlKit::Core::utf8(file)));
    }
    return {};
}

bool hasOutput(const fs::path& output) {
    std::error_code error;
    return !fs::is_empty(output, error) && !error;
}

std::expected<bool, Error> renders(const SelfTestOptions& options, Capability capability, std::stop_token stop, const Shared::LineHandler& lines) {
    const fs::path output = options.workFolder / "out";
    if (auto reset = resetFolder(output); !reset)
        return std::unexpected(reset.error());
    lines(Shared::OutputStream::Out, std::format("Self-test: {} on {}", sceneName(capability.engine), deviceName(capability.device)));
    Shared::PodmanRunner runner{std::string(containerName)};
    const std::stop_callback cancel(stop, [&runner] {
        runner.cancel();
    });
    const Shared::RenderOptions render{.image = options.image,
                                       .workspace = options.workFolder / "project",
                                       .output = output,
                                       .memoryMegabytes = options.memoryMegabytes,
                                       .blendPath = std::format("{}.blend", sceneName(capability.engine)),
                                       .device = capability.device};
    const auto status = runner.run(Shared::renderArguments(runner.name(), render), lines);
    if (!status)
        return std::unexpected(status.error());
    return *status == 0 && hasOutput(output);
}

}

std::expected<std::vector<Capability>, Error> runSelfTest(const SelfTestOptions& options, std::stop_token stop, const Shared::LineHandler& lines) {
    if (auto written = writeScenes(options.workFolder / "project"); !written)
        return std::unexpected(written.error());
    std::vector<Capability> capabilities;
    for (const Capability capability : candidates) {
        if (stop.stop_requested())
            return RmlKit::Core::cancelled();
        const auto rendered = renders(options, capability, stop, lines);
        if (!rendered)
            return std::unexpected(rendered.error());
        if (*rendered)
            capabilities.push_back(capability);
    }
    std::error_code error;
    fs::remove_all(options.workFolder, error);
    if (error)
        return fail("self-test-folder", std::format("{} cannot be removed: {}", RmlKit::Core::utf8(options.workFolder), error.message()));
    return capabilities;
}

}
