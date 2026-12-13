#pragma once

#include <cstdint>
#include <optional>
#include <string_view>

namespace Rendavia::Node {

struct ProgressLine {
    std::optional<std::int32_t> frame;
    std::optional<float> sampleFraction;
    std::optional<std::string_view> saved;
};

ProgressLine parseProgressLine(std::string_view line);

}
