#include "Shared/Podman/PodmanRunner.h"

#include <algorithm>
#include <chrono>
#include <utility>

#include <glaze/glaze.hpp>
#include <reproc++/drain.hpp>
#include <reproc++/reproc.hpp>

#include "RmlKit/Core/Utf8Path.h"

namespace Rendavia::Shared::PodmanJson {

struct InfoDevice {
    std::string id;
};

struct InfoHost {
    std::vector<InfoDevice> discoveredDevices;
};

struct InfoVersion {
    std::string version;
};

struct InfoDocument {
    InfoHost host;
    InfoVersion version;
};

}

template <>
struct glz::meta<Rendavia::Shared::PodmanJson::InfoVersion> {
    using T = Rendavia::Shared::PodmanJson::InfoVersion;
    static constexpr auto value = glz::object("Version", &T::version);
};

namespace Rendavia::Shared {

namespace {

using namespace PodmanJson;
using RmlKit::Core::fail;

constexpr std::string_view gpuDevice = "nvidia.com/gpu=all";

class LineBuffer final {
public:
    LineBuffer(OutputStream stream, const LineHandler& lines) : stream(stream), lines(lines) {}

    std::error_code operator()(reproc::stream, const std::uint8_t* buffer, std::size_t size) {
        pending.append(reinterpret_cast<const char*>(buffer), size);
        std::size_t start = 0;
        for (std::size_t end = pending.find_first_of("\r\n"); end != std::string::npos; end = pending.find_first_of("\r\n", start)) {
            if (end > start)
                lines(stream, std::string_view(pending).substr(start, end - start));
            start = end + 1;
        }
        pending.erase(0, start);
        return {};
    }

    void flush() {
        if (!pending.empty())
            lines(stream, pending);
        pending.clear();
    }

private:
    OutputStream stream;
    const LineHandler& lines;
    std::string pending;
};

std::string_view cyclesDevice(Device device) {
    switch (device) {
    case Device::Optix:
        return "OPTIX";
    case Device::Cuda:
        return "CUDA";
    case Device::Hip:
        return "HIP";
    case Device::Cpu:
        return "CPU";
    }
    std::unreachable();
}

std::string blendStem(std::string_view blendPath) {
    const std::size_t slash = blendPath.find_last_of('/');
    const std::string_view name = slash == std::string_view::npos ? blendPath : blendPath.substr(slash + 1);
    return std::string(name.substr(0, name.rfind(".blend")));
}

//! The container keeps its SELinux label, gets no swap, no pull, no core files and a /tmp that runs no programs; it replaces a container of a node that crashed.
std::vector<std::string> containerArguments(std::string_view containerName, std::uint32_t memoryMegabytes) {
    const std::string memory = std::to_string(memoryMegabytes) + "m";
    return {"run",
            "--name",
            std::string(containerName),
            "--rm",
            "--replace",
            "--pull=never",
            "--network=none",
            "--read-only",
            "--cap-drop=all",
            "--security-opt=no-new-privileges",
            "--userns=keep-id",
            "--pids-limit=4096",
            "--ulimit=core=0",
            "--memory=" + memory,
            "--memory-swap=" + memory,
            "--tmpfs",
            "/tmp:rw,nosuid,nodev,noexec"};
}

//! paths.py finds the files that the scene names with another letter case or an absolute path of the friend's PC; an older image has no paths.py.
std::vector<std::string> blenderArguments(std::string_view blendPath) {
    return {"blender",
            "-b",
            "--factory-startup",
            "--disable-autoexec",
            "--addons",
            "bl_ext.system.noorray_blender",
            "/job/project/" + std::string(blendPath),
            "--python-expr",
            "import os\nif os.path.exists('/opt/rendavia/paths.py'): exec(compile(open('/opt/rendavia/paths.py').read(), 'paths.py', 'exec'))"};
}

void append(std::vector<std::string>& target, std::vector<std::string> source) {
    target.insert(target.end(), std::make_move_iterator(source.begin()), std::make_move_iterator(source.end()));
}

}

bool isRenderImage(std::string_view image) {
    if (!image.starts_with(renderImage))
        return false;
    const std::string_view digest = image.substr(renderImage.size());
    return digest.size() == 64 && std::ranges::all_of(digest, [](char letter) {
               return (letter >= '0' && letter <= '9') || (letter >= 'a' && letter <= 'f');
           });
}

std::vector<std::string> renderArguments(std::string_view containerName, const RenderOptions& options) {
    std::vector<std::string> arguments = containerArguments(containerName, options.memoryMegabytes);
    append(arguments, {"--device", std::string(gpuDevice), "-v", RmlKit::Core::utf8(options.workspace) + ":/job/project:rw,Z", "-v",
                       RmlKit::Core::utf8(options.output) + ":/job/out:rw,Z", options.image});
    append(arguments, blenderArguments(options.blendPath));
    append(arguments, {"-o", "/job/out/" + blendStem(options.blendPath) + "_####", "-s", std::to_string(options.startFrame), "-e",
                       std::to_string(options.endFrame), "-a", "--", "--cycles-device", std::string(cyclesDevice(options.device))});
    return arguments;
}

std::vector<std::string> inspectArguments(std::string_view containerName, const InspectOptions& options) {
    std::vector<std::string> arguments = containerArguments(containerName, options.memoryMegabytes);
    append(arguments, {"-v", RmlKit::Core::utf8(options.workspace) + ":/job/project:ro,Z", options.image});
    append(arguments, blenderArguments(options.blendPath));
    append(arguments, {"--python", "/opt/rendavia/inspect.py"});
    return arguments;
}

std::expected<int, RmlKit::Core::Error> runPodman(std::span<const std::string> arguments, const LineHandler& lines) {
    std::vector<std::string> command{"podman"};
    command.insert(command.end(), arguments.begin(), arguments.end());
    reproc::options options;
    options.redirect.in.type = reproc::redirect::discard;
    options.redirect.out.type = reproc::redirect::pipe;
    options.redirect.err.type = reproc::redirect::pipe;
    reproc::process process;
    if (const std::error_code error = process.start(command, options))
        return fail("podman-start", "Podman does not start: " + error.message());
    LineBuffer out(OutputStream::Out, lines);
    LineBuffer err(OutputStream::Err, lines);
    const std::error_code drainError = reproc::drain(process, out, err);
    out.flush();
    err.flush();
    const auto [status, waitError] = process.wait(reproc::infinite);
    if (drainError)
        return fail("podman-read", "Podman output cannot be read: " + drainError.message());
    if (waitError)
        return fail("podman-wait", "Podman does not stop: " + waitError.message());
    return status;
}

std::expected<PodmanInfo, RmlKit::Core::Error> readPodmanInfo() {
    std::string json;
    std::string errors;
    const std::vector<std::string> arguments{"info", "--format", "json"};
    const auto status = runPodman(arguments, [&](OutputStream stream, std::string_view line) {
        std::string& target = stream == OutputStream::Out ? json : errors;
        target.append(line).push_back('\n');
    });
    if (!status)
        return std::unexpected(status.error());
    if (*status != 0)
        return fail("podman-info", "podman info failed with exit code " + std::to_string(*status) + ": " + errors);
    InfoDocument document;
    if (const auto error = glz::read<glz::opts{.error_on_unknown_keys = false}>(document, json))
        return fail("podman-info", "podman info returned invalid JSON: " + glz::format_error(error, json));
    const bool gpu = std::ranges::any_of(document.host.discoveredDevices, [](const InfoDevice& device) {
        return device.id == gpuDevice;
    });
    return PodmanInfo{std::move(document.version.version), gpu};
}

PodmanRunner::PodmanRunner(std::string containerName) : containerName(std::move(containerName)) {}

std::expected<int, RmlKit::Core::Error> PodmanRunner::run(std::span<const std::string> arguments, const LineHandler& lines) {
    {
        const std::scoped_lock lock(mutex);
        if (cancelRequested)
            return RmlKit::Core::cancelled();
        running = true;
    }
    auto status = runPodman(arguments, lines);
    const std::scoped_lock lock(mutex);
    running = false;
    finished.notify_all();
    if (cancelRequested)
        return RmlKit::Core::cancelled();
    return status;
}

void PodmanRunner::cancel() {
    std::unique_lock lock(mutex);
    cancelRequested = true;
    while (running) {
        lock.unlock();
        stopContainer();
        lock.lock();
        finished.wait_for(lock, std::chrono::seconds(1), [this] {
            return !running;
        });
    }
}

void PodmanRunner::stopContainer() const {
    const std::vector<std::string> arguments{"stop", "--ignore", "--time=10", containerName};
    static_cast<void>(runPodman(arguments, [](OutputStream, std::string_view) {}));
}

}
