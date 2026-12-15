#include "Server/Inspect/BlendFile.h"

#include <cstdio>
#include <cstring>
#include <memory>

#include <zlib.h>
#include <zstd.h>

namespace Rendavia::Server {

namespace {

using RmlKit::Core::Error;
using RmlKit::Core::fail;

constexpr std::size_t chunkBytes = 1 << 20;
constexpr std::uint64_t maxDnaBytes = 16 << 20;
constexpr std::uint64_t maxIdBlock = 16 << 20;

struct FileCloser {
    void operator()(std::FILE* file) const { std::fclose(file); }
};

//! Gives the plain bytes of a blend file in order, and stops at the limits of the inspection.
class Source final {
public:
    Source(std::unique_ptr<std::FILE, FileCloser> file, const BlendLimits& limits) : file(std::move(file)), limits(limits) {}

    ~Source() {
        if (zstd)
            ZSTD_freeDCtx(zstd);
        if (gzip)
            inflateEnd(&inflater);
    }

    std::expected<void, Error> start() {
        unsigned char magic[4]{};
        const std::size_t got = std::fread(magic, 1, sizeof(magic), file.get());
        input.assign(reinterpret_cast<const char*>(magic), got);
        if (got == 4 && magic[0] == 0x28 && magic[1] == 0xb5 && magic[2] == 0x2f && magic[3] == 0xfd) {
            zstd = ZSTD_createDCtx();
            if (!zstd || ZSTD_isError(ZSTD_DCtx_setParameter(zstd, ZSTD_d_windowLogMax, 27)))
                return fail("blend-read", "The zstd reader does not start.");
        } else if (got >= 2 && magic[0] == 0x1f && magic[1] == 0x8b) {
            if (inflateInit2(&inflater, 15 + 32) != Z_OK)
                return fail("blend-read", "The gzip reader does not start.");
            gzip = true;
        }
        return {};
    }

    std::expected<void, Error> read(char* target, std::size_t size) {
        while (size > 0) {
            if (position == output.size()) {
                if (auto filled = fill(); !filled)
                    return filled;
                if (output.empty())
                    return fail("blend-read", "The blend file ends inside a block.");
            }
            const std::size_t part = std::min(size, output.size() - position);
            if (target) {
                std::memcpy(target, output.data() + position, part);
                target += part;
            }
            position += part;
            size -= part;
        }
        return {};
    }

private:
    std::expected<void, Error> fill() {
        output.clear();
        position = 0;
        if (std::chrono::steady_clock::now() > limits.deadline)
            return fail("blend-slow", "The check of the blend file takes too long.");
        if (zstd)
            return fillZstd();
        if (gzip)
            return fillGzip();
        if (!input.empty()) {
            output = std::move(input);
            input.clear();
        } else {
            output.resize(chunkBytes);
            output.resize(std::fread(output.data(), 1, chunkBytes, file.get()));
        }
        return count(output.size());
    }

    bool refillInput() {
        if (inputPosition < input.size())
            return true;
        input.resize(chunkBytes);
        input.resize(std::fread(input.data(), 1, chunkBytes, file.get()));
        inputPosition = 0;
        return !input.empty();
    }

    std::expected<void, Error> fillZstd() {
        output.resize(chunkBytes);
        ZSTD_outBuffer out{output.data(), output.size(), 0};
        while (out.pos == 0 && refillInput()) {
            ZSTD_inBuffer in{input.data(), input.size(), inputPosition};
            const std::size_t result = ZSTD_decompressStream(zstd, &out, &in);
            inputPosition = in.pos;
            if (ZSTD_isError(result))
                return fail("blend-read", std::string("The zstd data of the blend file is broken: ") + ZSTD_getErrorName(result));
        }
        output.resize(out.pos);
        return count(out.pos);
    }

    std::expected<void, Error> fillGzip() {
        output.resize(chunkBytes);
        inflater.next_out = reinterpret_cast<Bytef*>(output.data());
        inflater.avail_out = static_cast<uInt>(output.size());
        while (inflater.avail_out == output.size() && !gzipEnded && refillInput()) {
            inflater.next_in = reinterpret_cast<Bytef*>(input.data() + inputPosition);
            inflater.avail_in = static_cast<uInt>(input.size() - inputPosition);
            const int result = inflate(&inflater, Z_NO_FLUSH);
            inputPosition = input.size() - inflater.avail_in;
            if (result == Z_STREAM_END)
                gzipEnded = true;
            else if (result != Z_OK && result != Z_BUF_ERROR)
                return fail("blend-read", "The gzip data of the blend file is broken.");
        }
        output.resize(output.size() - inflater.avail_out);
        return count(output.size());
    }

    std::expected<void, Error> count(const std::size_t bytes) {
        total += bytes;
        if (total > limits.maxBytes)
            return fail("blend-large", "The blend file is too large to check.");
        return {};
    }

    std::unique_ptr<std::FILE, FileCloser> file;
    const BlendLimits& limits;
    ZSTD_DCtx* zstd = nullptr;
    z_stream inflater{};
    bool gzip = false;
    bool gzipEnded = false;
    std::string input;
    std::size_t inputPosition = 0;
    std::string output;
    std::size_t position = 0;
    std::uint64_t total = 0;
};

template <typename T>
T little(const char* bytes) {
    T value{};
    std::memcpy(&value, bytes, sizeof(T));
    return value;
}

std::string_view baseName(std::string_view name) {
    while (!name.empty() && (name.front() == '*' || name.front() == '('))
        name.remove_prefix(1);
    return name.substr(0, std::min(name.find('['), name.find(')')));
}

std::size_t arrayLength(std::string_view name) {
    std::size_t length = 1;
    for (std::size_t open = name.find('['); open != std::string_view::npos; open = name.find('[', open + 1)) {
        std::size_t dimension = 0;
        for (std::size_t at = open + 1; at < name.size() && name[at] >= '0' && name[at] <= '9'; ++at)
            dimension = dimension * 10 + static_cast<std::size_t>(name[at] - '0');
        length *= dimension;
    }
    return length;
}

bool isPointer(std::string_view name) {
    return name.starts_with('*') || name.starts_with("(*");
}

bool codeIs(const std::array<char, 4>& code, std::string_view name) {
    return std::string_view(code.data(), 4) == name;
}

}

std::expected<BlendFile, Error> BlendFile::read(const std::filesystem::path& path, const BlendLimits& limits) {
    std::unique_ptr<std::FILE, FileCloser> file(std::fopen(path.c_str(), "rb"));
    if (!file)
        return fail("blend-read", "The blend file does not open.");
    Source source(std::move(file), limits);
    if (auto started = source.start(); !started)
        return std::unexpected(started.error());

    BlendFile blend;
    char header[17]{};
    if (auto got = source.read(header, 12); !got)
        return std::unexpected(got.error());
    if (std::string_view(header, 7) != "BLENDER")
        return fail("blend-format", "The file is not a blend file.");
    bool large = false;
    if (header[7] >= '0' && header[7] <= '9') {
        //! A Blender 5 header gives its own size, then the format of the block headers.
        const int size = (header[7] - '0') * 10 + (header[8] - '0');
        if (size != 17)
            return fail("blend-format", "The blend file has an unknown header.");
        if (auto got = source.read(header + 12, 5); !got)
            return std::unexpected(got.error());
        if (header[9] != '-' || std::string_view(header + 10, 2) != "01" || header[12] != 'v')
            return fail("blend-format", "The blend file has an unknown header.");
        large = true;
    } else {
        if (header[7] != '-' && header[7] != '_')
            return fail("blend-format", "The blend file has an unknown header.");
        if (header[8] == 'V')
            return fail("blend-format", "Blend files of big-endian computers are not supported.");
        if (header[8] != 'v')
            return fail("blend-format", "The blend file has an unknown header.");
        blend.pointerBytes = header[7] == '-' ? 8 : 4;
    }

    std::uint64_t keptBytes = 0;
    bool ended = false;
    std::string discard;
    while (!ended) {
        Block block;
        std::int64_t length = 0;
        char head[32]{};
        if (large) {
            if (auto got = source.read(head, 32); !got)
                return std::unexpected(got.error());
            std::memcpy(block.code.data(), head, 4);
            block.sdna = little<std::uint32_t>(head + 4);
            block.address = little<std::uint64_t>(head + 8);
            length = little<std::int64_t>(head + 16);
            const auto count = little<std::int64_t>(head + 24);
            if (count < 0)
                return fail("blend-format", "The blend file has a broken block.");
            block.count = static_cast<std::uint64_t>(count);
        } else {
            const std::size_t size = 16 + static_cast<std::size_t>(blend.pointerBytes);
            if (auto got = source.read(head, size); !got)
                return std::unexpected(got.error());
            std::memcpy(block.code.data(), head, 4);
            length = little<std::int32_t>(head + 4);
            block.address = blend.pointerBytes == 8 ? little<std::uint64_t>(head + 8) : little<std::uint32_t>(head + 8);
            block.sdna = little<std::uint32_t>(head + 8 + blend.pointerBytes);
            const auto count = little<std::int32_t>(head + 12 + blend.pointerBytes);
            if (count < 0)
                return fail("blend-format", "The blend file has a broken block.");
            block.count = static_cast<std::uint64_t>(count);
        }
        if (length < 0)
            return fail("blend-format", "The blend file has a broken block.");
        const auto bytes = static_cast<std::uint64_t>(length);
        if (codeIs(block.code, "ENDB"))
            break;
        const bool dna = codeIs(block.code, "DNA1");
        const bool data = codeIs(block.code, "DATA");
        const bool id = block.code[2] == 0 && block.code[3] == 0;
        const bool keep = dna ? bytes <= maxDnaBytes : data ? bytes <= maxDataBlock : id ? bytes <= maxIdBlock : codeIs(block.code, "GLOB");
        if (!keep) {
            for (std::uint64_t left = bytes; left > 0;) {
                const std::size_t part = static_cast<std::size_t>(std::min<std::uint64_t>(left, chunkBytes));
                if (auto got = source.read(nullptr, part); !got)
                    return std::unexpected(got.error());
                left -= part;
            }
            if (dna)
                return fail("blend-format", "The blend file has a too large struct description.");
            continue;
        }
        keptBytes += bytes;
        if (keptBytes > limits.maxKeptBytes)
            return fail("blend-large", "The blend file has too many objects to check.");
        block.data.resize(static_cast<std::size_t>(bytes));
        if (auto got = source.read(block.data.data(), block.data.size()); !got)
            return std::unexpected(got.error());
        if (dna) {
            if (auto described = blend.readDna(block.data); !described)
                return std::unexpected(described.error());
            ended = true;
            continue;
        }
        blend.byAddress.emplace(block.address, blend.kept.size());
        blend.kept.push_back(std::move(block));
    }
    if (blend.structs.empty())
        return fail("blend-format", "The blend file has no struct description.");
    return blend;
}

std::expected<void, Error> BlendFile::readDna(const std::string_view data) {
    std::size_t at = 0;
    const auto broken = [] {
        return fail("blend-format", "The struct description of the blend file is broken.");
    };
    const auto tag = [&](std::string_view expected) {
        if (data.substr(at, 4) != expected)
            return false;
        at += 4;
        return true;
    };
    const auto integer = [&](std::uint32_t& value) {
        if (at + 4 > data.size())
            return false;
        value = little<std::uint32_t>(data.data() + at);
        at += 4;
        return true;
    };
    const auto align = [&] {
        at = (at + 3) & ~std::size_t(3);
    };
    const auto strings = [&](std::vector<std::string>& into, std::string_view name) {
        std::uint32_t count = 0;
        if (!tag(name) || !integer(count) || count > data.size())
            return false;
        into.reserve(count);
        for (std::uint32_t index = 0; index < count; ++index) {
            const std::size_t end = data.find('\0', at);
            if (end == std::string_view::npos)
                return false;
            into.emplace_back(data.substr(at, end - at));
            at = end + 1;
        }
        align();
        return true;
    };
    if (!tag("SDNA") || !strings(names, "NAME") || !strings(types, "TYPE") || !tag("TLEN"))
        return broken();
    if (at + types.size() * 2 > data.size())
        return broken();
    for (std::size_t index = 0; index < types.size(); ++index)
        lengths.push_back(little<std::uint16_t>(data.data() + at + index * 2));
    at += types.size() * 2;
    align();
    std::uint32_t count = 0;
    if (!tag("STRC") || !integer(count) || count > data.size())
        return broken();
    for (std::uint32_t index = 0; index < count; ++index) {
        if (at + 4 > data.size())
            return broken();
        Struct described{.type = little<std::uint16_t>(data.data() + at), .fields = {}};
        const std::size_t fields = little<std::uint16_t>(data.data() + at + 2);
        at += 4;
        if (described.type >= types.size() || at + fields * 4 > data.size())
            return broken();
        for (std::size_t field = 0; field < fields; ++field) {
            const std::size_t type = little<std::uint16_t>(data.data() + at);
            const std::size_t name = little<std::uint16_t>(data.data() + at + 2);
            at += 4;
            if (type >= types.size() || name >= names.size())
                return broken();
            described.fields.emplace_back(type, name);
        }
        structByName.emplace(types[described.type], structs.size());
        structByType.emplace(described.type, structs.size());
        structs.push_back(std::move(described));
    }
    return {};
}

const BlendFile::Block* BlendFile::block(const std::uint64_t address) const {
    const auto found = byAddress.find(address);
    return found == byAddress.end() ? nullptr : &kept[found->second];
}

std::string_view BlendFile::structName(const Block& block) const {
    return block.sdna < structs.size() ? std::string_view(types[structs[block.sdna].type]) : std::string_view();
}

bool BlendFile::isId(const Block& block) const {
    if (block.code[2] != 0 || block.code[3] != 0 || block.sdna >= structs.size())
        return false;
    const Struct& described = structs[block.sdna];
    return types[described.type] == "ID" || (!described.fields.empty() && types[described.fields.front().first] == "ID");
}

std::optional<std::size_t> BlendFile::structOf(const std::size_t type) const {
    const auto found = structByType.find(type);
    return found == structByType.end() ? std::nullopt : std::optional(found->second);
}

std::size_t BlendFile::fieldSize(const std::size_t type, const std::string_view name) const {
    return (isPointer(name) ? static_cast<std::size_t>(pointerBytes) : lengths[type]) * arrayLength(name);
}

std::optional<BlendFile::Field> BlendFile::field(const std::string_view owner, const std::string_view path) const {
    const auto found = structByName.find(std::string(owner));
    if (found == structByName.end())
        return std::nullopt;
    std::size_t structIndex = found->second;
    std::size_t base = 0;
    std::string_view rest = path;
    while (true) {
        const std::string_view part = rest.substr(0, rest.find('.'));
        rest = part.size() == rest.size() ? std::string_view() : rest.substr(part.size() + 1);
        std::size_t offset = 0;
        std::optional<Field> matched;
        for (const auto& [type, name] : structs[structIndex].fields) {
            if (baseName(names[name]) == part) {
                matched = Field{.offset = base + offset, .size = fieldSize(type, names[name]), .type = type, .pointer = isPointer(names[name])};
                break;
            }
            offset += fieldSize(type, names[name]);
        }
        if (!matched || rest.empty())
            return matched;
        const auto nested = structOf(matched->type);
        if (matched->pointer || !nested)
            return std::nullopt;
        structIndex = *nested;
        base = matched->offset;
    }
}

std::int64_t BlendFile::number(const Block& block, const Field& field) const {
    if (field.pointer || field.offset + field.size > block.data.size())
        return 0;
    const char* at = block.data.data() + field.offset;
    const bool unsignedType = types[field.type].starts_with('u');
    switch (lengths[field.type]) {
    case 1:
        return unsignedType ? little<std::uint8_t>(at) : little<std::int8_t>(at);
    case 2:
        return unsignedType ? little<std::uint16_t>(at) : little<std::int16_t>(at);
    case 4:
        return unsignedType ? little<std::uint32_t>(at) : little<std::int32_t>(at);
    case 8:
        return little<std::int64_t>(at);
    default:
        return 0;
    }
}

std::string BlendFile::text(const Block& block, const Field& field) const {
    if (field.offset >= block.data.size())
        return {};
    const std::string_view bytes(block.data.data() + field.offset, std::min(field.size, block.data.size() - field.offset));
    return std::string(bytes.substr(0, bytes.find('\0')));
}

std::uint64_t BlendFile::pointer(const Block& block, const std::size_t offset) const {
    if (offset + static_cast<std::size_t>(pointerBytes) > block.data.size())
        return 0;
    return pointerBytes == 8 ? little<std::uint64_t>(block.data.data() + offset) : little<std::uint32_t>(block.data.data() + offset);
}

const std::vector<std::size_t>& BlendFile::pointerOffsets(const std::size_t structIndex) const {
    if (const auto cached = offsetCache.find(structIndex); cached != offsetCache.end())
        return cached->second;
    std::vector<std::size_t> offsets;
    std::size_t offset = 0;
    for (const auto& [type, nameIndex] : structs[structIndex].fields) {
        const std::string_view name = names[nameIndex];
        const std::size_t length = arrayLength(name);
        if (isPointer(name)) {
            for (std::size_t element = 0; element < length; ++element)
                offsets.push_back(offset + element * static_cast<std::size_t>(pointerBytes));
        } else if (const auto nested = structOf(type); nested && *nested != structIndex) {
            const std::vector<std::size_t> inner = pointerOffsets(*nested);
            for (std::size_t element = 0; element < length; ++element)
                for (const std::size_t at : inner)
                    offsets.push_back(offset + element * lengths[type] + at);
        }
        offset += fieldSize(type, name);
    }
    return offsetCache.emplace(structIndex, std::move(offsets)).first->second;
}

std::vector<std::uint64_t> BlendFile::pointers(const Block& block) const {
    std::vector<std::uint64_t> found;
    const auto add = [&](const std::size_t offset) {
        if (const std::uint64_t address = pointer(block, offset); address != 0)
            found.push_back(address);
    };
    //! Blender writes arrays of pointers and raw data as blocks of struct 0, so each word of them may be an address.
    if (block.sdna == 0 && codeIs(block.code, "DATA")) {
        for (std::size_t offset = 0; offset + static_cast<std::size_t>(pointerBytes) <= block.data.size(); offset += static_cast<std::size_t>(pointerBytes))
            add(offset);
        return found;
    }
    if (block.sdna >= structs.size())
        return found;
    const std::size_t size = lengths[structs[block.sdna].type];
    if (size == 0)
        return found;
    const std::vector<std::size_t>& offsets = pointerOffsets(block.sdna);
    for (std::uint64_t element = 0; element < block.count && (element + 1) * size <= block.data.size(); ++element)
        for (const std::size_t offset : offsets)
            add(static_cast<std::size_t>(element * size + offset));
    return found;
}

}
