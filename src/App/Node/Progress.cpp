#include "App/Node/Progress.h"

#include <charconv>

namespace Rendavia::Node {

namespace {

std::string_view afterMarker(std::string_view line, std::string_view marker) {
    const std::size_t at = line.find(marker);
    if (at == std::string_view::npos)
        return {};
    std::string_view rest = line.substr(at + marker.size());
    while (rest.starts_with(' '))
        rest.remove_prefix(1);
    return rest;
}

template <typename Number>
std::optional<Number> leadingNumber(std::string_view& text) {
    Number value{};
    const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), value);
    if (error != std::errc())
        return std::nullopt;
    text.remove_prefix(static_cast<std::size_t>(end - text.data()));
    return value;
}

std::optional<std::int32_t> readFrame(std::string_view line) {
    std::string_view rest = afterMarker(line, "Fra:");
    return leadingNumber<std::int32_t>(rest);
}

std::optional<float> readSampleFraction(std::string_view line) {
    std::string_view rest = afterMarker(line, "Sample ");
    const std::optional<std::int32_t> done = leadingNumber<std::int32_t>(rest);
    if (!done || !rest.starts_with('/'))
        return std::nullopt;
    rest.remove_prefix(1);
    const std::optional<std::int32_t> total = leadingNumber<std::int32_t>(rest);
    if (!total || *total <= 0 || *done < 0 || *done > *total)
        return std::nullopt;
    return static_cast<float>(*done) / static_cast<float>(*total);
}

std::optional<std::string_view> readSaved(std::string_view line) {
    std::string_view rest = afterMarker(line, "Saved:");
    if (!rest.starts_with('\''))
        return std::nullopt;
    rest.remove_prefix(1);
    const std::size_t end = rest.find('\'');
    if (end == std::string_view::npos || end == 0)
        return std::nullopt;
    return rest.substr(0, end);
}

}

ProgressLine parseProgressLine(std::string_view line) {
    return {.frame = readFrame(line), .sampleFraction = readSampleFraction(line), .saved = readSaved(line)};
}

}
