#include "Server/Inspect/BlendInspection.h"

#include <algorithm>
#include <cctype>
#include <deque>
#include <iterator>
#include <map>
#include <set>
#include <unordered_set>

namespace Rendavia::Server {

namespace {

using RmlKit::Core::Error;
using RmlKit::Core::fail;

constexpr std::string_view project = "/job/project";
constexpr std::size_t maxLibraryReads = 64;
constexpr std::size_t maxTiles = 10000;
constexpr std::int64_t imageFile = 1;
constexpr std::int64_t imageSequence = 2;
constexpr std::int64_t imageMovie = 3;
constexpr std::int64_t imageTiled = 6;
constexpr std::int64_t clipSequence = 1;

struct Scene {
    std::int32_t start = 1;
    std::int32_t end = 1;
    std::int32_t step = 1;
};

std::string lower(std::string_view text) {
    std::string lowered(text);
    std::ranges::transform(lowered, lowered.begin(), [](unsigned char c) {
        return static_cast<char>(std::tolower(c));
    });
    return lowered;
}

//! Normalizes a path like os.path.normpath of Python on Linux.
std::string normal(std::string_view path) {
    if (path.empty())
        return ".";
    std::string normalized = std::filesystem::path(path).lexically_normal().generic_string();
    while (normalized.size() > 1 && normalized.ends_with('/'))
        normalized.pop_back();
    return normalized.empty() ? "." : normalized;
}

std::string parentOf(std::string_view path) {
    const std::size_t slash = path.rfind('/');
    return slash == std::string_view::npos ? std::string() : std::string(path.substr(0, slash));
}

//! The folder of a project file as Blender sees it in the render container.
std::string virtualFolder(std::string_view projectPath) {
    return parentOf(std::string(project) + "/" + std::string(projectPath));
}

std::string absolutePath(std::string_view path, std::string_view folder) {
    if (!path.starts_with("//"))
        return std::string(path);
    const std::string_view rest = path.substr(2);
    if (rest.starts_with('/'))
        return std::string(rest);
    return std::string(folder) + "/" + std::string(rest);
}

std::optional<std::string> insideProject(std::string_view normalized) {
    if (normalized.size() > project.size() + 1 && normalized.starts_with(project) && normalized[project.size()] == '/')
        return std::string(normalized.substr(project.size() + 1));
    return std::nullopt;
}

//! The last run of digits in a file name, as the pattern (\d+)(?!.*\d) of inspect.py finds it.
std::optional<std::pair<std::size_t, std::size_t>> lastDigits(std::string_view name) {
    std::size_t end = name.size();
    while (end > 0 && !std::isdigit(static_cast<unsigned char>(name[end - 1])))
        --end;
    if (end == 0)
        return std::nullopt;
    std::size_t start = end;
    while (start > 0 && std::isdigit(static_cast<unsigned char>(name[start - 1])))
        --start;
    return std::pair(start, end);
}

std::string zeroFilled(std::int64_t number, std::size_t width) {
    std::string digits = std::to_string(number < 0 ? -number : number);
    const std::size_t sign = number < 0 ? 1 : 0;
    if (digits.size() + sign < width)
        digits.insert(0, width - digits.size() - sign, '0');
    return number < 0 ? "-" + digits : digits;
}

std::string framePath(std::string_view path, std::int64_t frame) {
    const std::size_t slash = path.rfind('/');
    const std::size_t nameStart = slash == std::string_view::npos ? 0 : slash + 1;
    const auto digits = lastDigits(path.substr(nameStart));
    if (!digits)
        return std::string(path);
    const std::size_t start = nameStart + digits->first;
    const std::size_t end = nameStart + digits->second;
    return std::string(path.substr(0, start)) + zeroFilled(frame, end - start) + std::string(path.substr(end));
}

std::vector<std::string> pathParts(std::string_view path) {
    std::vector<std::string> parts;
    std::size_t start = 0;
    while (start <= path.size()) {
        std::size_t end = path.find_first_of("/\\", start);
        if (end == std::string_view::npos)
            end = path.size();
        const std::string_view part = path.substr(start, end - start);
        if (!part.empty() && part != "." && part != ".." && !part.ends_with(':'))
            parts.emplace_back(part);
        start = end + 1;
    }
    return parts;
}

//! A path into the datafiles of any Blender install is a bundled asset that the Blender of the render has.
bool bundled(std::string_view path) {
    const auto parts = pathParts(path);
    for (std::size_t start = 0; start + 1 < parts.size(); ++start)
        if (lower(parts[start]) == "datafiles" && lower(parts[start + 1]) == "assets")
            return true;
    return false;
}

class Inspection final {
public:
    Inspection(const InspectInput& input, const BlendLimits& limits) : input(input), limits(limits) {
        for (const auto& [path, disk] : input.files) {
            lowered.emplace_back(lower(path), path);
            folders[parentOf(path)].push_back(path.substr(path.rfind('/') + 1));
        }
        std::ranges::sort(lowered);
    }

    std::expected<InspectReport, Error> run() {
        const auto main = open(input.blendPath);
        if (!main)
            return std::unexpected(main.error());
        if (auto read = readScene(*main); !read)
            return std::unexpected(read.error());
        inspectFile(*main, input.blendPath, std::nullopt);
        while (!pending.empty()) {
            if (reads >= maxLibraryReads)
                return fail("blend-libraries", "The blend file links too many libraries to check.");
            const auto [path, roots] = std::move(*pending.begin());
            pending.erase(pending.begin());
            const auto library = open(path);
            if (!library) {
                if (library.error().code == "blend-slow" || library.error().code == "blend-large")
                    return std::unexpected(library.error());
                continue;
            }
            inspectFile(*library, path, roots);
        }
        for (auto& [shown, path] : missing)
            report.missing.push_back(std::move(path));
        return std::move(report);
    }

private:
    std::expected<BlendFile, Error> open(const std::string& projectPath) {
        ++reads;
        return BlendFile::read(input.files.at(projectPath), limits);
    }

    bool exists(std::string_view normalized) const {
        const auto inside = insideProject(normalized);
        return inside && input.files.contains(*inside);
    }

    //! Finds the file by the longest end of its path that names one file of the project, as paths.py does.
    std::optional<std::string> find(std::string_view path) const {
        auto parts = pathParts(path);
        for (auto& part : parts)
            part = lower(part);
        for (std::size_t start = 0; start < parts.size(); ++start) {
            std::string tail;
            for (std::size_t index = start; index < parts.size(); ++index)
                tail += (index == start ? "" : "/") + parts[index];
            std::optional<std::string> found;
            std::size_t count = 0;
            for (const auto& [key, original] : lowered)
                if (key == tail || (key.size() > tail.size() && key.ends_with(tail) && key[key.size() - tail.size() - 1] == '/')) {
                    found = original;
                    ++count;
                }
            if (count == 1)
                return std::string(project) + "/" + *found;
            if (count > 1)
                return std::nullopt;
        }
        return std::nullopt;
    }

    //! A file of a sequence is there when any frame with the same digit count is there, as any_frame_path of inspect.py checks.
    bool anyFrame(std::string_view normalized) const {
        const auto inside = insideProject(normalized);
        if (!inside)
            return false;
        if (input.files.contains(*inside))
            return true;
        const std::string name = inside->substr(inside->rfind('/') + 1);
        const auto digits = lastDigits(name);
        if (!digits)
            return false;
        const auto folder = folders.find(parentOf(*inside));
        if (folder == folders.end())
            return false;
        const std::string_view prefix = std::string_view(name).substr(0, digits->first);
        const std::string_view suffix = std::string_view(name).substr(digits->second);
        const std::size_t width = digits->second - digits->first;
        return std::ranges::any_of(folder->second, [&](std::string_view candidate) {
            if (candidate.size() < prefix.size() + width + suffix.size() || !candidate.starts_with(prefix) || !candidate.ends_with(suffix))
                return false;
            return std::all_of(candidate.begin() + static_cast<std::ptrdiff_t>(prefix.size()),
                               candidate.begin() + static_cast<std::ptrdiff_t>(prefix.size() + width), [](unsigned char c) {
                                   return std::isdigit(c) != 0;
                               });
        });
    }

    std::expected<void, Error> readScene(const BlendFile& blend) {
        const BlendFile::Block* scene = nullptr;
        const auto current = blend.field("FileGlobal", "curscene");
        for (const auto& block : blend.blocks())
            if (current && std::string_view(block.code.data(), 4) == "GLOB")
                scene = blend.block(blend.pointer(block, current->offset));
        if (!scene || std::string_view(scene->code.data(), 2) != "SC")
            for (const auto& block : blend.blocks())
                if (std::string_view(block.code.data(), 4) == std::string_view("SC\0\0", 4)) {
                    scene = &block;
                    break;
                }
        if (!scene)
            return fail("blend-scene", "The blend file has no scene.");
        const auto number = [&](std::string_view path) -> std::int64_t {
            const auto found = blend.field("Scene", path);
            return found ? blend.number(*scene, *found) : 0;
        };
        const auto engine = blend.field("Scene", "r.engine");
        const std::string engineName = engine ? blend.text(*scene, *engine) : std::string();
        static const std::map<std::string, Engine, std::less<>> engines{{"CYCLES", Engine::Cycles},
                                                                        {"BLENDER_EEVEE", Engine::Eevee},
                                                                        {"BLENDER_EEVEE_NEXT", Engine::Eevee},
                                                                        {"BLENDER_WORKBENCH", Engine::Workbench},
                                                                        {"NOORRAY", Engine::NoorRay}};
        const auto knownEngine = engines.find(engineName);
        report.blendPath = input.blendPath;
        report.engine = knownEngine == engines.end() ? Engine::Other : knownEngine->second;
        report.frameStart = static_cast<std::int32_t>(number("r.sfra"));
        report.frameEnd = static_cast<std::int32_t>(number("r.efra"));
        report.frameStep = static_cast<std::int32_t>(number("r.frame_step"));
        const double scale = static_cast<double>(number("r.size")) / 100.0;
        report.width = static_cast<std::int32_t>(static_cast<double>(number("r.xsch")) * scale);
        report.height = static_cast<std::int32_t>(static_cast<double>(number("r.ysch")) * scale);
        const auto format = outputFormat(number("r.im_format.imtype"));
        report.outputFormat = format.first;
        report.video = format.second;
        frames = Scene{.start = report.frameStart, .end = report.frameEnd, .step = report.frameStep};
        return {};
    }

    static std::pair<std::string, bool> outputFormat(std::int64_t type) {
        static const std::map<std::int64_t, std::pair<std::string, bool>> formats{
            {0, {"TARGA", false}},     {1, {"IRIS", false}},      {4, {"JPEG", false}},    {14, {"TARGA_RAW", false}}, {15, {"AVI_RAW", true}},
            {16, {"AVI_JPEG", true}},  {17, {"PNG", false}},      {20, {"BMP", false}},    {21, {"HDR", false}},       {22, {"TIFF", false}},
            {23, {"OPEN_EXR", false}}, {24, {"FFMPEG", true}},    {26, {"CINEON", false}}, {27, {"DPX", false}},       {28, {"OPEN_EXR_MULTILAYER", false}},
            {29, {"DDS", false}},      {30, {"JPEG2000", false}}, {31, {"H264", true}},    {32, {"XVID", true}},       {33, {"THEORA", true}},
            {34, {"PSD", false}},      {35, {"WEBP", false}},     {37, {"AVIF", false}}};
        const auto found = formats.find(type);
        return found == formats.end() ? std::pair(std::string("OTHER"), false) : found->second;
    }

    std::vector<std::int64_t> volumeFrames(const BlendFile& blend, const BlendFile::Block& volume) const {
        const auto number = [&](std::string_view name) -> std::int64_t {
            const auto found = blend.field("Volume", name);
            return found ? blend.number(volume, *found) : 0;
        };
        const std::int64_t duration = number("frame_duration");
        const std::int64_t first = number("frame_start");
        const std::int64_t offset = number("frame_offset");
        const std::int64_t mode = number("sequence_mode");
        std::vector<std::int64_t> result;
        if (frames.step <= 0)
            return result;
        for (std::int64_t sceneFrame = frames.start; sceneFrame <= frames.end && result.size() < maxTiles; sceneFrame += frames.step) {
            std::int64_t frame = sceneFrame - first + 1;
            if (mode == 0 && (frame < 1 || frame > duration))
                continue;
            if (mode == 1)
                frame = std::clamp<std::int64_t>(frame, 1, std::max<std::int64_t>(duration, 1));
            else if (mode == 2 && duration > 0)
                frame = ((frame - 1) % duration + duration) % duration + 1;
            else if (mode == 3) {
                const std::int64_t period = std::max<std::int64_t>(2 * duration - 2, 1);
                frame = ((frame - 1) % period + period) % period + 1;
                if (frame > duration)
                    frame = period - frame + 2;
            }
            result.push_back(frame + offset);
        }
        return result;
    }

    std::vector<std::int64_t> tiles(const BlendFile& blend, const BlendFile::Block& image) const {
        std::vector<std::int64_t> numbers;
        const auto list = blend.field("Image", "tiles");
        const auto number = blend.field("ImageTile", "tile_number");
        const auto next = blend.field("ImageTile", "next");
        if (!list || !number || !next)
            return numbers;
        for (const BlendFile::Block* tile = blend.block(blend.pointer(image, list->offset)); tile && numbers.size() < maxTiles;
             tile = blend.block(blend.pointer(*tile, next->offset)))
            numbers.push_back(blend.number(*tile, *number));
        return numbers;
    }

    bool packed(const BlendFile& blend, std::string_view kind, const BlendFile::Block& block) const {
        for (const std::string_view name : {"packedfile", "packedfiles"})
            if (const auto found = blend.field(kind, name); found && blend.pointer(block, found->offset) != 0)
                return true;
        return false;
    }

    void addMissing(const std::string& path, bool absolute) {
        const std::string normalized = normal(path);
        if (exists(normalized))
            return;
        const auto inside = insideProject(normalized);
        const std::string shown = inside ? *inside : normalized;
        missing[shown] = MissingPath{.path = shown, .absolute = absolute, .outsideProject = !inside};
    }

    //! Checks one data-block with a file path and gives the project path of the file when it is found.
    std::optional<std::string> checkBlock(const BlendFile& blend, std::string_view kind, const BlendFile::Block& block, const std::string& folder) {
        auto pathField = blend.field(kind, "filepath");
        if (!pathField)
            pathField = blend.field(kind, "name");
        if (!pathField)
            return std::nullopt;
        //! Blender on Linux reads the backslashes of a path from Windows as slashes.
        std::string filepath = blend.text(block, *pathField);
        std::ranges::replace(filepath, '\\', '/');
        if (filepath.empty() || filepath == "<builtin>" || packed(blend, kind, block))
            return std::nullopt;
        const auto number = [&](std::string_view name) -> std::int64_t {
            const auto found = blend.field(kind, name);
            return found ? blend.number(block, *found) : 0;
        };
        const std::int64_t source = kind == "Image" || kind == "MovieClip" ? number("source") : 0;
        if (kind == "Image" && source != imageFile && source != imageSequence && source != imageMovie && source != imageTiled)
            return std::nullopt;
        const std::vector<std::int64_t> tileNumbers = kind == "Image" && source == imageTiled ? tiles(blend, block) : std::vector<std::int64_t>{};
        std::string lookup = filepath;
        std::string tile;
        if (!tileNumbers.empty()) {
            tile = std::to_string(tileNumbers.front());
            if (const std::size_t at = lookup.find("<UDIM>"); at != std::string::npos)
                lookup.replace(at, 6, tile);
        }

        //! paths.py first points the block to a file of the project or of Blender, then inspect.py checks the files it needs.
        std::string base = absolutePath(filepath, folder);
        if (!exists(normal(absolutePath(lookup, folder)))) {
            if (bundled(lookup))
                return std::nullopt;
            if (auto found = find(lookup)) {
                if (!tile.empty()) {
                    const std::size_t slash = found->rfind('/');
                    if (const std::size_t at = found->find(tile, slash); at != std::string::npos)
                        found->replace(at, tile.size(), "<UDIM>");
                }
                base = *found;
            }
        }
        const bool absolute = !filepath.starts_with("//");
        if (kind == "Volume" && number("is_sequence") != 0) {
            for (const std::int64_t frame : volumeFrames(blend, block))
                addMissing(framePath(base, frame), absolute);
        } else if (!tileNumbers.empty()) {
            for (const std::int64_t number : tileNumbers) {
                std::string path = base;
                for (std::size_t at = path.find("<UDIM>"); at != std::string::npos; at = path.find("<UDIM>", at))
                    path.replace(at, 6, std::to_string(number));
                addMissing(path, absolute);
            }
        } else if ((kind == "Image" && source == imageSequence) || (kind == "MovieClip" && source == clipSequence)) {
            if (!anyFrame(normal(base)))
                addMissing(base, absolute);
        } else {
            addMissing(base, absolute);
        }
        return insideProject(normal(base));
    }

    //! Follows the pointers from the linked data-blocks, so that a library gives only the files of what the scene uses.
    std::vector<const BlendFile::Block*> reachable(const BlendFile& blend, const std::optional<std::set<std::string>>& roots) const {
        std::vector<const BlendFile::Block*> found;
        const auto name = blend.field("ID", "name");
        std::unordered_set<std::uint64_t> seen;
        std::deque<const BlendFile::Block*> queue;
        for (const auto& block : blend.blocks()) {
            if (!blend.isId(block))
                continue;
            if (!roots || (name && roots->contains(blend.text(block, *name)) && blend.structName(block) != "ID")) {
                seen.insert(block.address);
                queue.push_back(&block);
            }
        }
        if (!roots)
            return {queue.begin(), queue.end()};
        while (!queue.empty()) {
            const BlendFile::Block* block = queue.front();
            queue.pop_front();
            found.push_back(block);
            for (const std::uint64_t address : blend.pointers(*block))
                if (const BlendFile::Block* next = blend.block(address); next && seen.insert(address).second)
                    queue.push_back(next);
        }
        return found;
    }

    void inspectFile(const BlendFile& blend, const std::string& projectPath, const std::optional<std::set<std::string>>& roots) {
        static const std::set<std::string, std::less<>> kinds{"Image", "Library", "MovieClip", "bSound", "Volume", "CacheFile", "VFont"};
        const std::string folder = virtualFolder(projectPath);
        const auto blocks = reachable(blend, roots);
        const auto name = blend.field("ID", "name");
        const auto lib = blend.field("ID", "lib");
        for (const BlendFile::Block* block : blocks) {
            if (!blend.isId(*block))
                continue;
            const std::string_view kind = blend.structName(*block);
            if (!kinds.contains(kind))
                continue;
            const auto found = checkBlock(blend, kind, *block, folder);
            if (kind != "Library" || !found || !input.files.contains(*found) || !name || !lib)
                continue;
            std::set<std::string> linked;
            for (const BlendFile::Block* other : blocks)
                if (blend.isId(*other) && blend.structName(*other) == "ID" && blend.pointer(*other, lib->offset) == block->address)
                    linked.insert(blend.text(*other, *name));
            std::set<std::string>& done = libraries[*found];
            std::set<std::string> fresh;
            std::ranges::set_difference(linked, done, std::inserter(fresh, fresh.end()));
            if (fresh.empty())
                continue;
            done.insert(fresh.begin(), fresh.end());
            pending[*found].insert(fresh.begin(), fresh.end());
        }
    }

    const InspectInput& input;
    const BlendLimits& limits;
    std::vector<std::pair<std::string, std::string>> lowered;
    std::unordered_map<std::string, std::vector<std::string>> folders;
    InspectReport report;
    Scene frames;
    std::map<std::string, MissingPath> missing;
    std::map<std::string, std::set<std::string>> libraries;
    std::map<std::string, std::set<std::string>> pending;
    std::size_t reads = 0;
};

}

std::expected<InspectReport, Error> inspectBlend(const InspectInput& input, const BlendLimits& limits) {
    if (!input.files.contains(input.blendPath))
        return fail("blend-missing", "The blend file is not one of the files of the job.");
    return Inspection(input, limits).run();
}

}
