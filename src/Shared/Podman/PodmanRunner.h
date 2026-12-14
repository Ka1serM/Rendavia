#pragma once

#include <condition_variable>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <functional>
#include <mutex>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "RmlKit/Core/Error.h"
#include "Shared/Api.h"

namespace Rendavia::Shared {

enum class OutputStream : std::uint8_t { Out, Err };

using LineHandler = std::function<void(OutputStream, std::string_view)>;

struct RenderOptions {
    std::string image;
    std::filesystem::path workspace;
    std::filesystem::path output;
    std::uint32_t memoryMegabytes = 0;
    std::string blendPath;
    std::int32_t startFrame = 1;
    std::int32_t endFrame = 1;
    Device device = Device::Cpu;
};

struct InspectOptions {
    std::string image;
    std::filesystem::path workspace;
    std::uint32_t memoryMegabytes = 0;
    std::string blendPath;
};

struct PodmanInfo {
    std::string version;
    bool gpu = false;
};

//! A node runs only the render image of Rendavia, named by its digest, whatever the hub sends.
constexpr std::string_view renderImage = "ghcr.io/ka1serm/rendavia-render@sha256:";
bool isRenderImage(std::string_view image);

std::vector<std::string> renderArguments(std::string_view containerName, const RenderOptions& options);
std::vector<std::string> inspectArguments(std::string_view containerName, const InspectOptions& options);

std::expected<int, RmlKit::Core::Error> runPodman(std::span<const std::string> arguments, const LineHandler& lines);
std::expected<PodmanInfo, RmlKit::Core::Error> readPodmanInfo();

class PodmanRunner final {
public:
    explicit PodmanRunner(std::string containerName);

    const std::string& name() const { return containerName; }
    std::expected<int, RmlKit::Core::Error> run(std::span<const std::string> arguments, const LineHandler& lines);
    void cancel();

private:
    void stopContainer() const;

    std::string containerName;
    std::mutex mutex;
    std::condition_variable finished;
    bool running = false;
    bool cancelRequested = false;
};

}
