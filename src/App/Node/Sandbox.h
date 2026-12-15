#pragma once

#include <cstdint>
#include <filesystem>
#include <functional>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "RmlKit/Rpc/Method.h"
#include "Shared/Api.h"

namespace Rendavia::Node {

using LineHandler = std::function<void(std::string_view)>;

//! A GPU by the PCI location that Cycles shows, such as 0000:28:00, and by its number in CUDA or HIP in PCI order.
struct Gpu {
    std::string location;
    std::string name;
    Device device = Device::Optix;
    std::int32_t index = 0;
    std::int64_t memoryBytes = 0;
    bool operator==(const Gpu&) const = default;
};

//! A program that reads its own folder and the system, writes only one folder, has no network and cannot reach the other programs of the user.
struct SandboxCommand {
    std::filesystem::path program;
    std::vector<std::string> arguments;
    std::filesystem::path readable;
    std::filesystem::path writable;
    std::vector<std::pair<std::string, std::string>> environment;
    std::uint32_t memoryMegabytes = 0;
    //! The only GPU that the program may use; without it the program sees every GPU, which only the list of the GPUs needs.
    std::optional<Gpu> gpu;
};

//! Cuts the output of a program into lines at each line feed or carriage return, as Blender rewrites its progress line.
class LineSplitter final {
public:
    explicit LineSplitter(const LineHandler& lines) : lines(lines) {}

    void add(std::string_view bytes);
    void flush();

private:
    const LineHandler& lines;
    std::string pending;
};

class Sandbox final {
public:
    Sandbox() = default;
    Sandbox(const Sandbox&) = delete;
    Sandbox& operator=(const Sandbox&) = delete;

    //! Gives the exit code of the program; its standard output and error arrive line by line.
    RmlKit::Rpc::Result<int> run(const SandboxCommand& command, const LineHandler& lines);
    void cancel();

private:
    std::mutex mutex;
#if PLATFORM_WINDOWS
    void* job = nullptr;
#else
    int pid = 0;
#endif
    bool cancelRequested = false;
};

}
