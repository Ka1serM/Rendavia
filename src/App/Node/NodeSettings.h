#pragma once

#include <cstdint>
#include <filesystem>
#include <optional>

#include "App/Node/Sandbox.h"

namespace Rendavia::Node {

struct NodeSettings {
    std::uint32_t memoryMegabytes = 0;
    std::uint32_t cacheMegabytes = 0;
    std::filesystem::path cacheFolder;
    std::filesystem::path dataFolder;
    std::optional<Gpu> gpu;
};

}
