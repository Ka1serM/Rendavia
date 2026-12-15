#pragma once

#include <array>
#include <chrono>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "RmlKit/Core/Error.h"

namespace Rendavia::Server {

struct BlendLimits {
    std::uint64_t maxBytes = 16ull << 30;
    std::uint64_t maxKeptBytes = 256ull << 20;
    std::chrono::steady_clock::time_point deadline = std::chrono::steady_clock::time_point::max();
};

//! Reads the blocks of a blend file, plain, gzip or zstd, and its own description of the structs in them.
class BlendFile final {
public:
    //! A data block larger than this is geometry or pixels, so the reader skips its bytes.
    static constexpr std::uint64_t maxDataBlock = 64 << 10;

    struct Block {
        std::array<char, 4> code{};
        std::uint32_t sdna = 0;
        std::uint64_t address = 0;
        std::uint64_t count = 0;
        std::string data;
    };
    struct Field {
        std::size_t offset = 0;
        std::size_t size = 0;
        std::size_t type = 0;
        bool pointer = false;
    };

    static std::expected<BlendFile, RmlKit::Core::Error> read(const std::filesystem::path& path, const BlendLimits& limits);

    std::span<const Block> blocks() const { return kept; }
    const Block* block(std::uint64_t address) const;
    std::string_view structName(const Block& block) const;
    bool isId(const Block& block) const;
    //! Finds a field of a struct by its name, and a dotted name goes into the nested structs.
    std::optional<Field> field(std::string_view structName, std::string_view path) const;
    std::int64_t number(const Block& block, const Field& field) const;
    std::string text(const Block& block, const Field& field) const;
    std::uint64_t pointer(const Block& block, std::size_t offset) const;
    //! Every address that a block holds, so that the blocks it points to can be followed.
    std::vector<std::uint64_t> pointers(const Block& block) const;
    int pointerSize() const { return pointerBytes; }

private:
    struct Struct {
        std::size_t type = 0;
        std::vector<std::pair<std::size_t, std::size_t>> fields;
    };

    std::expected<void, RmlKit::Core::Error> readDna(std::string_view data);
    std::optional<std::size_t> structOf(std::size_t type) const;
    std::size_t fieldSize(std::size_t type, std::string_view name) const;
    const std::vector<std::size_t>& pointerOffsets(std::size_t structIndex) const;

    int pointerBytes = 8;
    std::vector<Block> kept;
    std::unordered_map<std::uint64_t, std::size_t> byAddress;
    std::vector<std::string> names;
    std::vector<std::string> types;
    std::vector<std::size_t> lengths;
    std::vector<Struct> structs;
    std::unordered_map<std::string, std::size_t> structByName;
    std::unordered_map<std::size_t, std::size_t> structByType;
    mutable std::unordered_map<std::size_t, std::vector<std::size_t>> offsetCache;
};

}
