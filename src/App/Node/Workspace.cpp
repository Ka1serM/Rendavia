#include "App/Node/Workspace.h"

#include <algorithm>
#include <format>
#include <system_error>
#include <utility>

#if defined(__linux__)
#include <cerrno>
#include <cstring>

#include <fcntl.h>
#include <linux/openat2.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <unistd.h>
#endif

#include "App/Node/BlobCache.h"
#include "RmlKit/Core/Utf8Path.h"

namespace Rendavia::Node {

namespace {

using RmlKit::Core::fail;
using RmlKit::Core::utf8;
using RmlKit::Rpc::Result;

constexpr auto executableBits = std::filesystem::perms::owner_exec | std::filesystem::perms::group_exec | std::filesystem::perms::others_exec;

Result<void> fileFailure(std::string code, const std::filesystem::path& path, const std::error_code& error) {
    return fail(std::move(code), std::format("{}: {}", utf8(path), error.message()));
}

#if defined(__linux__)
class FileDescriptor final {
public:
    explicit FileDescriptor(int descriptor) : descriptor(descriptor) {}
    ~FileDescriptor() {
        if (descriptor >= 0)
            ::close(descriptor);
    }
    FileDescriptor(const FileDescriptor&) = delete;
    FileDescriptor& operator=(const FileDescriptor&) = delete;

    int get() const { return descriptor; }

private:
    int descriptor;
};

Result<void> systemFailure(std::string code, const std::filesystem::path& path) {
    return fail(std::move(code), std::format("{}: {}", utf8(path), std::strerror(errno)));
}
#endif

}

bool isSafeRelative(const std::filesystem::path& path) {
    if (path.empty() || path.has_root_name() || path.has_root_directory())
        return false;
    return std::ranges::none_of(path, [](const std::filesystem::path& part) {
        return part == ".." || part == ".";
    });
}

Result<std::vector<FileStamp>> listFiles(const std::filesystem::path& folder) {
    std::vector<FileStamp> files;
    std::error_code error;
    for (auto entry = std::filesystem::recursive_directory_iterator(folder, error); !error && entry != std::filesystem::recursive_directory_iterator();
         entry.increment(error)) {
        if (entry->is_symlink() || !entry->is_regular_file())
            continue;
        files.push_back({.path = utf8(entry->path().lexically_relative(folder).generic_u8string()),
                         .size = static_cast<std::int64_t>(entry->file_size()),
                         .modified = entry->last_write_time()});
    }
    if (error)
        return std::unexpected(fileFailure("workspace-list", folder, error).error());
    std::ranges::sort(files, {}, &FileStamp::path);
    return files;
}

#if defined(__linux__)
Result<void> copyFile(const std::filesystem::path& source, const std::filesystem::path& target) {
    const FileDescriptor input(::open(source.c_str(), O_RDONLY | O_CLOEXEC));
    if (input.get() < 0)
        return systemFailure("workspace-open", source);
    const FileDescriptor output(::open(target.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0644));
    if (output.get() < 0)
        return systemFailure("workspace-create", target);
    for (;;) {
        const ssize_t copied = ::copy_file_range(input.get(), nullptr, output.get(), nullptr, 1 << 30, 0);
        if (copied < 0)
            return systemFailure("workspace-copy", target);
        if (copied == 0)
            return {};
    }
}
#else
Result<void> copyFile(const std::filesystem::path& source, const std::filesystem::path& target) {
    std::error_code error;
    if (std::filesystem::copy_file(source, target, error); error)
        return fileFailure("workspace-copy", target, error);
    return {};
}
#endif

#if defined(__linux__)
Result<void> copyContained(const std::filesystem::path& root, const std::filesystem::path& relative, const std::filesystem::path& target) {
    const FileDescriptor folder(::open(root.c_str(), O_PATH | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW));
    if (folder.get() < 0)
        return systemFailure("output-open", root);
    //! O_NONBLOCK keeps a FIFO from blocking the open; fstat then turns it away.
    open_how how{};
    how.flags = O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK;
    how.resolve = RESOLVE_BENEATH | RESOLVE_NO_SYMLINKS | RESOLVE_NO_MAGICLINKS | RESOLVE_NO_XDEV;
    const FileDescriptor input(static_cast<int>(::syscall(SYS_openat2, folder.get(), relative.c_str(), &how, sizeof(how))));
    if (input.get() < 0)
        return systemFailure("output-open", root / relative);
    struct stat status {};
    if (::fstat(input.get(), &status) != 0 || !S_ISREG(status.st_mode))
        return fail("output-file", std::format("{} is not a regular file.", utf8(root / relative)));
    std::error_code error;
    if (std::filesystem::create_directories(target.parent_path(), error); error)
        return fileFailure("output-folder", target.parent_path(), error);
    const FileDescriptor output(::open(target.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC | O_NOFOLLOW, 0600));
    if (output.get() < 0)
        return systemFailure("output-create", target);
    for (;;) {
        const ssize_t copied = ::copy_file_range(input.get(), nullptr, output.get(), nullptr, 1 << 30, 0);
        if (copied < 0)
            return systemFailure("output-copy", target);
        if (copied == 0)
            return {};
    }
}
#else
Result<void> copyContained(const std::filesystem::path& root, const std::filesystem::path& relative, const std::filesystem::path& target) {
    std::error_code error;
    std::filesystem::path path = root;
    for (const std::filesystem::path& part : relative) {
        path /= part;
        const std::filesystem::file_status status = std::filesystem::symlink_status(path, error);
        if (error)
            return fileFailure("output-open", path, error);
        const bool last = path == root / relative;
        if (std::filesystem::is_symlink(status) || (last ? !std::filesystem::is_regular_file(status) : !std::filesystem::is_directory(status)))
            return fail("output-file", std::format("{} is not a regular file in the output.", utf8(path)));
    }
    if (std::filesystem::create_directories(target.parent_path(), error); error)
        return fileFailure("output-folder", target.parent_path(), error);
    if (std::filesystem::copy_file(path, target, std::filesystem::copy_options::overwrite_existing, error); error)
        return fileFailure("output-copy", target, error);
    return {};
}
#endif

Workspace::Workspace(std::filesystem::path folder) : folder(std::move(folder)), project(this->folder / "project"), output(this->folder / "out") {}

Workspace::~Workspace() {
    std::error_code error;
    std::filesystem::remove_all(folder, error);
}

Result<void> Workspace::fill(std::span<const FileEntry> files, const std::filesystem::path& blobFolder) {
    std::error_code error;
    std::filesystem::remove_all(folder, error);
    if (std::filesystem::create_directories(project, error); error)
        return fileFailure("workspace-folder", project, error);
    if (std::filesystem::create_directories(output, error); error)
        return fileFailure("workspace-folder", output, error);
    for (const FileEntry& file : files) {
        const std::filesystem::path relative = RmlKit::Core::pathFromUtf8(file.path.c_str());
        if (!isSafeRelative(relative))
            return fail("workspace-path", std::format("The project path {} leaves the project folder.", file.path));
        const std::filesystem::path target = project / relative;
        if (std::filesystem::create_directories(target.parent_path(), error); error)
            return fileFailure("workspace-folder", target.parent_path(), error);
        if (auto copied = copyFile(blobPath(blobFolder, file.hash), target); !copied)
            return copied;
        if (!file.executable)
            continue;
        if (std::filesystem::permissions(target, executableBits, std::filesystem::perm_options::add, error); error)
            return fileFailure("workspace-mode", target, error);
    }
    auto listed = listFiles(project);
    if (!listed)
        return std::unexpected(listed.error());
    original = std::move(*listed);
    return {};
}

Result<std::vector<std::string>> Workspace::changedFiles() const {
    auto current = listFiles(project);
    if (!current)
        return std::unexpected(current.error());
    std::vector<std::string> changed;
    for (FileStamp& file : *current) {
        const auto before = std::ranges::lower_bound(original, file.path, {}, &FileStamp::path);
        if (before != original.end() && before->path == file.path && before->size == file.size && before->modified == file.modified)
            continue;
        changed.push_back(std::move(file.path));
    }
    return changed;
}

}
