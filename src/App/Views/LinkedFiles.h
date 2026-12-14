#pragma once

#include <filesystem>
#include <functional>
#include <span>
#include <string>
#include <unordered_set>
#include <vector>

#include "Shared/Api.h"

namespace Rendavia::App {

//! A linked file that the app found on this PC, and the path in the project that the job gets for it.
struct LinkedFile {
    std::filesystem::path local;
    std::string path;
};

//! Finds each missed file at the place that the scene names, else by the longest end of its path in the .blend folder and the search folders.
std::vector<LinkedFile> findLinkedFiles(const std::vector<MissingPath>& missing, const std::filesystem::path& blendFolder,
                                        std::span<const std::filesystem::path> searchFolders, const std::unordered_set<std::string>& taken,
                                        const std::function<bool()>& cancelled);

}
