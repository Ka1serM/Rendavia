#pragma once

#include <cstdint>
#include <filesystem>

namespace Rendavia::Node {

struct NodeSettings {
    std::uint32_t memoryMegabytes = 0;
    std::uint32_t cacheMegabytes = 0;
    std::filesystem::path cacheFolder;
};

}
