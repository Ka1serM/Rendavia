#include "App/Views/LinkedFiles.h"

#include <algorithm>
#include <cctype>
#include <optional>
#include <string_view>
#include <system_error>
#include <unordered_map>
#include <utility>

#include "RmlKit/Core/Utf8Path.h"

namespace Rendavia::App {

namespace {

namespace fs = std::filesystem;

constexpr std::size_t maxSearchedFiles = 200000;
constexpr std::size_t minFrameDigits = 3;
constexpr std::string_view containerRoot = "/job/";
constexpr std::string_view linkedFolder = "linked/";

std::string lower(std::string_view text) {
    std::string result(text);
    for (char& letter : result)
        letter = static_cast<char>(std::tolower(static_cast<unsigned char>(letter)));
    return result;
}

std::string generic(const fs::path& path) {
    const std::u8string text = path.generic_u8string();
    return {text.begin(), text.end()};
}

//! The names of a path without the drive, "." and "..", with the slashes of Windows and of Linux.
std::vector<std::string> parts(const std::string_view path) {
    std::vector<std::string> names;
    std::size_t start = 0;
    while (start <= path.size()) {
        const std::size_t end = std::min(path.find_first_of("/\\", start), path.size());
        const std::string_view name = path.substr(start, end - start);
        if (!name.empty() && name != "." && name != ".." && !name.ends_with(':'))
            names.emplace_back(name);
        start = end + 1;
    }
    return names;
}

std::string join(const std::span<const std::string> names) {
    std::string joined;
    for (const std::string& name : names)
        joined.append(joined.empty() ? "" : "/").append(name);
    return joined;
}

class Index {
public:
    void add(const fs::path& folder, const std::function<bool()>& cancelled) {
        std::error_code error;
        fs::recursive_directory_iterator walk(folder, fs::directory_options::skip_permission_denied, error);
        for (; !error && walk != fs::recursive_directory_iterator() && count < maxSearchedFiles; walk.increment(error)) {
            if (cancelled())
                return;
            const std::string name = RmlKit::Core::utf8(walk->path().filename());
            std::error_code typeError;
            if (walk->is_directory(typeError)) {
                if (name.starts_with('.'))
                    walk.disable_recursion_pending();
                continue;
            }
            if (!walk->is_regular_file(typeError))
                continue;
            byName[lower(name)].emplace_back(lower(generic(walk->path())), walk->path());
            ++count;
        }
    }

    //! Like paths.py of the render image: the longest end of the path that names exactly one file wins, and two files name none.
    std::optional<fs::path> find(const std::string_view path) const {
        std::vector<std::string> names = parts(lower(path));
        if (names.empty())
            return std::nullopt;
        const auto candidates = byName.find(names.back());
        if (candidates == byName.end())
            return std::nullopt;
        for (std::size_t start = 0; start < names.size(); ++start) {
            const std::string tail = join(std::span(names).subspan(start));
            const fs::path* found = nullptr;
            std::size_t matches = 0;
            for (const auto& [full, local] : candidates->second)
                if (full == tail || full.ends_with("/" + tail)) {
                    found = &local;
                    ++matches;
                }
            if (matches == 1)
                return *found;
            if (matches > 1)
                return std::nullopt;
        }
        return std::nullopt;
    }

private:
    std::unordered_map<std::string, std::vector<std::pair<std::string, fs::path>>> byName;
    std::size_t count = 0;
};

//! The inspection shows a path inside the project relative to it, and a relative path above the project under /job/.
fs::path placeOf(const MissingPath& missing, const fs::path& blendFolder) {
    if (!missing.outsideProject)
        return blendFolder / RmlKit::Core::pathFromUtf8(missing.path.c_str());
    if (!missing.absolute && missing.path.starts_with(containerRoot))
        return blendFolder.parent_path() / RmlKit::Core::pathFromUtf8(missing.path.substr(containerRoot.size()).c_str());
    return RmlKit::Core::pathFromUtf8(missing.path.c_str());
}

//! A file outside the project goes under linked/, where paths.py of the render image finds it by the end of its path.
std::string projectPath(const MissingPath& missing) {
    if (!missing.outsideProject)
        return join(parts(missing.path));
    std::string_view rest = missing.path;
    if (!missing.absolute && rest.starts_with(containerRoot))
        rest.remove_prefix(containerRoot.size());
    const std::string joined = join(parts(rest));
    return joined.empty() ? std::string{} : std::string(linkedFolder) + joined;
}

bool isRegularFile(const fs::path& path) {
    std::error_code error;
    return fs::is_regular_file(path, error);
}

//! A frame sequence names one frame, so a file whose name ends in a number of three or more digits brings the frames beside it.
void addFrames(const LinkedFile& file, std::unordered_set<std::string>& used, std::vector<LinkedFile>& found) {
    const std::string name = RmlKit::Core::utf8(file.local.filename());
    const std::size_t last = name.find_last_of("0123456789");
    if (last == std::string::npos)
        return;
    std::size_t first = last;
    while (first > 0 && std::isdigit(static_cast<unsigned char>(name[first - 1])))
        --first;
    const std::size_t digits = last - first + 1;
    if (digits < minFrameDigits)
        return;
    const std::string_view prefix = std::string_view(name).substr(0, first);
    const std::string_view suffix = std::string_view(name).substr(last + 1);
    const std::size_t slash = file.path.rfind('/');
    const std::string folder = slash == std::string::npos ? std::string{} : file.path.substr(0, slash + 1);
    std::error_code error;
    for (fs::directory_iterator entry(file.local.parent_path(), error); !error && entry != fs::directory_iterator(); entry.increment(error)) {
        const std::string other = RmlKit::Core::utf8(entry->path().filename());
        if (other == name || other.size() != name.size() || !other.starts_with(prefix) || !other.ends_with(suffix))
            continue;
        const std::string_view number = std::string_view(other).substr(first, digits);
        if (!std::ranges::all_of(number, [](const char letter) {
                return std::isdigit(static_cast<unsigned char>(letter)) != 0;
            }))
            continue;
        std::string path = folder + other;
        if (!isRegularFile(entry->path()) || !used.insert(path).second)
            continue;
        found.push_back({.local = entry->path(), .path = std::move(path)});
    }
}

}

std::vector<LinkedFile> findLinkedFiles(const std::vector<MissingPath>& missing, const fs::path& blendFolder, const std::span<const fs::path> searchFolders,
                                        const std::unordered_set<std::string>& taken, const std::function<bool()>& cancelled) {
    std::vector<LinkedFile> found;
    std::unordered_set<std::string> used = taken;
    std::optional<Index> index;
    for (const MissingPath& entry : missing) {
        if (cancelled())
            return {};
        std::string path = projectPath(entry);
        if (path.empty() || used.contains(path))
            continue;
        fs::path local = placeOf(entry, blendFolder);
        if (!isRegularFile(local)) {
            if (!index) {
                index.emplace();
                index->add(blendFolder, cancelled);
                for (const fs::path& folder : searchFolders)
                    index->add(folder, cancelled);
            }
            const std::optional<fs::path> hit = index->find(entry.path);
            if (!hit)
                continue;
            local = *hit;
        }
        used.insert(path);
        found.push_back({.local = std::move(local), .path = std::move(path)});
        addFrames(LinkedFile{found.back()}, used, found);
    }
    return found;
}

}
