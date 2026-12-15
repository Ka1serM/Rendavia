#pragma once

#include <cstdint>
#include <filesystem>
#include <span>
#include <string>
#include <vector>

#include "RmlKit/Rpc/Method.h"
#include "Shared/Api.h"

namespace Rendavia::Node {

struct FileStamp {
    std::string path;
    std::int64_t size = 0;
    std::filesystem::file_time_type modified;
};

bool isSafeRelative(const std::filesystem::path& path);
RmlKit::Rpc::Result<std::vector<FileStamp>> listFiles(const std::filesystem::path& folder);
RmlKit::Rpc::Result<void> copyFile(const std::filesystem::path& source, const std::filesystem::path& target);
//! Copies a regular file that Blender wrote below root to target, and follows no symbolic link on the way, so a job cannot reach other files of the PC.
RmlKit::Rpc::Result<void> copyContained(const std::filesystem::path& root, const std::filesystem::path& relative, const std::filesystem::path& target);

class Workspace final {
public:
    explicit Workspace(std::filesystem::path folder);
    ~Workspace();
    Workspace(const Workspace&) = delete;
    Workspace& operator=(const Workspace&) = delete;

    const std::filesystem::path& getFolder() const { return folder; }
    const std::filesystem::path& getProject() const { return project; }
    const std::filesystem::path& getOutput() const { return output; }
    RmlKit::Rpc::Result<void> fill(std::span<const FileEntry> files, const std::filesystem::path& blobFolder);
    RmlKit::Rpc::Result<std::vector<std::string>> changedFiles() const;

private:
    std::filesystem::path folder;
    std::filesystem::path project;
    std::filesystem::path output;
    std::vector<FileStamp> original;
};

}
