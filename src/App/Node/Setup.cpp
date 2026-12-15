#include "App/Node/Setup.h"

#include <algorithm>
#include <format>
#include <system_error>
#include <utility>

#include "RmlKit/Core/Utf8Path.h"
#include "RmlKit/UI/Backend/EmbeddedResources.h"

namespace Rendavia::Node {

namespace {

constexpr std::string_view gpuCheck = "GPU in the sandbox";
constexpr std::size_t shownLines = 20;

SetupCheck passed(std::string_view name) {
    return SetupCheck{.name = std::string(name), .passed = true};
}

SetupCheck failed(std::string_view name, std::string problem) {
    return SetupCheck{.name = std::string(name), .problem = std::move(problem)};
}

RmlKit::Rpc::Result<std::vector<Gpu>> listGpus(const BlenderInstall& blender, const std::filesystem::path& folder, std::optional<Gpu> only) {
    std::error_code error;
    std::filesystem::remove_all(folder, error);
    auto command = blender.command(deviceArguments(RmlKit::UI::EmbeddedResources::read("Blender/devices.py")), folder, folder, 0, std::move(only));
    if (!command)
        return std::unexpected(std::move(command.error()));
    std::vector<std::string> lines;
    std::vector<Gpu> gpus;
    Sandbox sandbox;
    const auto status = sandbox.run(*command, [&](std::string_view line) {
        if (auto gpu = parseDeviceLine(line))
            gpus.push_back(std::move(*gpu));
        if (lines.size() < shownLines)
            lines.emplace_back(line);
    });
    std::filesystem::remove_all(folder, error);
    if (!status)
        return std::unexpected(status.error());
    std::string output;
    for (const std::string& line : lines)
        output.append("\n").append(line);
    if (*status != 0)
        return RmlKit::Core::fail("gpu-check", std::format("Blender stopped in the sandbox with exit code {}:{}", *status, output));
    if (gpus.empty())
        return RmlKit::Core::fail("gpu-check", "Blender finds no GPU in the sandbox. Install the driver of the GPU, then check again." + output);
    return gpus;
}

const Gpu* selectedIn(const std::vector<Gpu>& gpus, const std::string_view selected) {
    if (selected.empty())
        return gpus.size() == 1 ? &gpus.front() : nullptr;
    const auto found = std::ranges::find(gpus, selected, &Gpu::location);
    return found == gpus.end() ? nullptr : &*found;
}

SetupCheck checkGpu(const BlenderInstall& blender, const std::filesystem::path& folder, const std::string_view selected, SetupReport& report) {
    auto all = listGpus(blender, folder, std::nullopt);
    if (!all)
        return failed(gpuCheck, all.error().message);
    report.gpus = std::move(*all);
    const Gpu* gpu = selectedIn(report.gpus, selected);
    if (!gpu && selected.empty())
        return failed(gpuCheck, "This PC has more than one GPU. Select the GPU that renders for your friends.");
    if (!gpu)
        return failed(gpuCheck, std::format("This PC has no GPU at {}. Select another GPU.", selected));
    report.gpu = gpu->location;
    auto only = listGpus(blender, folder, *gpu);
    if (!only)
        return failed(gpuCheck, only.error().message);
    if (only->size() != 1 || only->front().location != gpu->location)
        return failed(gpuCheck, std::format("Blender sees other GPUs than the {} at {} in the sandbox.", gpu->name, gpu->location));
    return passed(gpuCheck);
}

}

SetupReport checkSetup(const BlenderInstall& blender, const std::filesystem::path& folder, const std::string_view selectedGpu) {
    SetupReport report;
    if (!blender.isInstalled()) {
        report.checks.push_back(failed(blenderCheck, "Blender is not installed for Rendavia."));
        return report;
    }
    report.checks.push_back(passed(blenderCheck));
    report.checks.push_back(checkGpu(blender, folder, selectedGpu, report));
    report.ready = report.checks.back().passed;
    return report;
}

std::optional<Gpu> renderingGpu(const SetupReport& report) {
    if (!report.ready)
        return std::nullopt;
    const auto found = std::ranges::find(report.gpus, report.gpu, &Gpu::location);
    if (found == report.gpus.end())
        return std::nullopt;
    return *found;
}

}
