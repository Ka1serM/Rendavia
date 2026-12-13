#pragma once

#include <cstdint>
#include <expected>
#include <filesystem>
#include <stop_token>
#include <string>
#include <vector>

#include "RmlKit/Core/Error.h"
#include "Shared/Api.h"
#include "Shared/Podman/PodmanRunner.h"

namespace Rendavia::Node {

struct SelfTestOptions {
    std::string image;
    std::filesystem::path scenes;
    std::filesystem::path workFolder;
    std::uint32_t memoryMegabytes = 0;
};

std::expected<std::vector<Capability>, RmlKit::Core::Error> runSelfTest(const SelfTestOptions& options, std::stop_token stop, const Shared::LineHandler& lines);

}
