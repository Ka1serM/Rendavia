#pragma once

#include <cstdint>
#include <filesystem>
#include <functional>
#include <optional>
#include <stop_token>
#include <string>
#include <string_view>
#include <vector>

#include "App/Node/Sandbox.h"
#include "RmlKit/Rpc/Method.h"
#include "Shared/Api.h"

namespace Rendavia::Node {

using StatusLine = std::function<void(std::string_view)>;

struct RenderRequest {
    std::filesystem::path project;
    std::filesystem::path output;
    std::string blendPath;
    std::int32_t startFrame = 1;
    std::int32_t endFrame = 1;
    Device device = Device::Optix;
};

//! Finds the files that the scene names with another letter case or an absolute path of the PC of its owner, before the render starts.
std::vector<std::string> renderArguments(const RenderRequest& request, std::string_view pathsScript);
//! Blender runs devices.py and prints a line for each GPU, which parseDeviceLine reads; a GPU that Cycles cannot use has the device Cpu.
std::vector<std::string> deviceArguments(std::string_view devicesScript);
std::optional<Gpu> parseDeviceLine(std::string_view line);

//! The official Blender build that every node renders with, the NoorRay extension in its system extensions and the DLSS weights that NoorRay reads.
class BlenderInstall final {
public:
    explicit BlenderInstall(const std::filesystem::path& dataFolder);

    const std::filesystem::path& getRoot() const { return root; }
    std::filesystem::path executable() const;
    bool isInstalled() const;
    RmlKit::Rpc::Result<void> install(const StatusLine& status, std::stop_token stop) const;
    //! Blender in the sandbox: it writes only the folder, keeps its home, caches and temporary files there and finds the project in RENDAVIA_PROJECT.
    RmlKit::Rpc::Result<SandboxCommand> command(std::vector<std::string> arguments, const std::filesystem::path& folder, const std::filesystem::path& project,
                                                std::uint32_t memoryMegabytes, std::optional<Gpu> gpu) const;

private:
    std::filesystem::path root;
};

}
