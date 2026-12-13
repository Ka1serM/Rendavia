#include "App/Views/UploadView.h"

#include <algorithm>
#include <array>
#include <cstdio>
#include <format>
#include <ranges>
#include <span>
#include <system_error>
#include <unordered_map>
#include <utility>

#include <monocypher.h>

#include "RmlKit/Core/Utf8Path.h"
#include "RmlKit/Rpc/Blob.h"
#include "RmlKit/UI/Backend/Dispatcher.h"
#include "RmlKit/UI/Backend/FileDialog.h"

namespace Rendavia::App {

namespace {

using RmlKit::Rpc::Result;
using RmlKit::UI::Dispatcher;

constexpr std::size_t hashBufferSize = 1 << 20;
constexpr std::int64_t progressBytes = 16 << 20;
constexpr std::array blendFilter{RmlKit::UI::FileFilter{"Blender file", "blend"}};

Rml::String sizeText(const std::int64_t bytes) {
    constexpr std::array units{"B", "KB", "MB", "GB", "TB"};
    double value = static_cast<double>(bytes);
    std::size_t unit = 0;
    while (value >= 1024.0 && unit + 1 < units.size()) {
        value /= 1024.0;
        ++unit;
    }
    return unit == 0 ? std::format("{} B", bytes) : std::format("{:.1f} {}", value, units[unit]);
}

std::string genericUtf8(const std::filesystem::path& path) {
    const std::u8string text = path.generic_u8string();
    return {text.begin(), text.end()};
}

std::string toHex(const std::span<const std::uint8_t> bytes) {
    constexpr std::string_view digits = "0123456789abcdef";
    std::string hex;
    hex.reserve(bytes.size() * 2);
    for (const std::uint8_t byte : bytes) {
        hex.push_back(digits[byte >> 4]);
        hex.push_back(digits[byte & 15]);
    }
    return hex;
}

class FolderHasher final {
public:
    FolderHasher(const std::atomic<bool>& stopped, std::stop_token stop) : stopped(stopped), stop(std::move(stop)) {}

    template <typename Report>
    Result<std::vector<FileEntry>> run(const std::filesystem::path& root, Report report) {
        std::vector<FileEntry> files;
        std::error_code error;
        std::filesystem::recursive_directory_iterator walk(root, error);
        for (; !error && walk != std::filesystem::recursive_directory_iterator(); walk.increment(error)) {
            if (cancelled())
                return RmlKit::Core::cancelled();
            const std::filesystem::directory_entry& entry = *walk;
            if (!entry.is_regular_file(error))
                continue;
            Result<FileEntry> file = hash(root, entry.path());
            if (!file)
                return std::unexpected(std::move(file.error()));
            progress.files += 1;
            files.push_back(std::move(*file));
            report(progress);
        }
        if (error)
            return RmlKit::Core::fail("scan", std::format("The app cannot read the folder {}: {}.", RmlKit::Core::utf8(root), error.message()));
        if (cancelled())
            return RmlKit::Core::cancelled();
        std::ranges::sort(files, {}, &FileEntry::path);
        return files;
    }

private:
    bool cancelled() const { return stopped.load() || stop.stop_requested(); }

    Result<FileEntry> hash(const std::filesystem::path& root, const std::filesystem::path& path) {
        const std::string name = RmlKit::Core::utf8(path);
        const RmlKit::Rpc::BlobFile file = RmlKit::Rpc::openBlobFile(path, "rb");
        if (!file)
            return RmlKit::Core::fail("scan", std::format("The app cannot open {}.", name));
        crypto_blake2b_ctx context;
        crypto_blake2b_init(&context, 32);
        std::int64_t size = 0;
        std::size_t count = 0;
        while ((count = std::fread(buffer.get(), 1, hashBufferSize, file.get())) > 0) {
            if (cancelled())
                return RmlKit::Core::cancelled();
            crypto_blake2b_update(&context, buffer.get(), count);
            size += static_cast<std::int64_t>(count);
            progress.bytes += static_cast<std::int64_t>(count);
        }
        if (std::ferror(file.get()))
            return RmlKit::Core::fail("scan", std::format("The app cannot read {}.", name));
        std::array<std::uint8_t, 32> digest{};
        crypto_blake2b_final(&context, digest.data());
        std::error_code error;
        const std::filesystem::perms permissions = std::filesystem::status(path, error).permissions();
        return FileEntry{
            .path = genericUtf8(path.lexically_relative(root)),
            .hash = toHex(digest),
            .size = size,
            .executable = !error && (permissions & std::filesystem::perms::owner_exec) != std::filesystem::perms::none,
        };
    }

    const std::atomic<bool>& stopped;
    std::stop_token stop;
    std::unique_ptr<std::uint8_t[]> buffer = std::make_unique<std::uint8_t[]>(hashBufferSize);
    ScanProgress progress;
};

bool isBlend(const FileEntry& file) {
    return file.path.ends_with(".blend");
}

}

UploadView::UploadView(const RmlKit::UI::Scope scope, RmlKit::UI::Router& router, SDL_Window* window, Created created)
    : router(router), window(window), client(scope.getClient()), created(std::move(created)), canPickBlend(scope, "canPickBlend", !PLATFORM_WEB),
      folderName(scope, "uploadFolder"), scanning(scope, "scanning"), scanText(scope, "scanText"), blends(scope, "blends"), blendPath(scope, "blendPath"),
      jobName(scope, "jobName"), renderers(scope, "renderers"), users(scope, "uploadUsers"), chosenUsers(scope, "chosenUsers"),
      userChoices(scope, "userChoices",
                  [this] {
                      return users().data | std::views::transform([this](const std::string& name) {
                                 return UserChoice{name, std::ranges::contains(chosenUsers(), name)};
                             })
                             | std::ranges::to<std::vector>();
                  }),
      uploading(scope, "uploading"), uploadProgress(scope, "uploadProgress"), uploadText(scope, "uploadText"), uploadError(scope, "uploadError") {
    RmlKit::UI::Model& model = scope.getModel();
    model.on("pickFolder", [this] {
        pickFolder();
    });
    model.on("pickBlend", [this] {
        pickBlend();
    });
    model.on("setRenderers", [this](const int choice) {
        renderers = static_cast<Renderers>(choice);
    });
    model.on("toggleUser", [this](const Rml::String& name) {
        toggleUser(name);
    });
    model.on("submitUpload", [this] {
        submit();
    });
    model.on("cancelUpload", [this] {
        reset();
        this->router.show("jobs");
    });
}

UploadView::~UploadView() {
    if (scanStop)
        scanStop->store(true);
}

void UploadView::reset() {
    if (scanStop)
        scanStop->store(true);
    scanStop.reset();
    upload.reset();
    root.clear();
    files.clear();
    queue.clear();
    folderName = "";
    scanning = false;
    scanText = "";
    blends = {};
    blendPath = "";
    jobName = "";
    renderers = Renderers::AdminOnly;
    chosenUsers = {};
    uploading = false;
    uploadProgress = 0.0f;
    uploadText = "";
    uploadError = "";
}

void UploadView::pickFolder() {
    if (uploading())
        return;
    RmlKit::UI::FileDialog::openFolder(window, RmlKit::UI::FolderKind::Replays, {}, [this, token = std::weak_ptr(alive)](std::filesystem::path folder) {
        if (token.expired() || folder.empty())
            return;
        scan(std::move(folder), {});
    });
}

void UploadView::pickBlend() {
    if (uploading())
        return;
    RmlKit::UI::FileDialog::openFile(window, blendFilter, {}, [this, token = std::weak_ptr(alive)](std::filesystem::path blend) {
        if (token.expired() || blend.empty())
            return;
        RmlKit::UI::FileDialog::openFolder(window, RmlKit::UI::FolderKind::Replays, blend.parent_path(), [this, token, blend](std::filesystem::path folder) {
            if (token.expired())
                return;
            const std::filesystem::path relative = blend.lexically_relative(folder);
            if (relative.empty() || *relative.begin() == "..") {
                reset();
                uploadError = "The project folder must contain the Blender file.";
                return;
            }
            scan(std::move(folder), genericUtf8(relative));
        });
    });
}

void UploadView::scan(std::filesystem::path folder, std::string blend) {
    reset();
    users.refetch();
    root = std::move(folder);
    folderName = RmlKit::Core::utf8(root);
    blendPath = blend;
    scanning = true;
    scanText = "Reading the folder...";
    scanStop = std::make_shared<std::atomic<bool>>(false);
    Dispatcher::run([this, stopped = scanStop, token = std::weak_ptr(alive), from = root](std::stop_token stop) {
        auto post = [&](auto action) {
            Dispatcher::postUi([this, stopped, token, action = std::move(action)]() mutable {
                if (token.expired() || stopped->load())
                    return;
                action();
            });
        };
        std::int64_t reportedBytes = 0;
        FolderHasher hasher(*stopped, std::move(stop));
        Result<std::vector<FileEntry>> result = hasher.run(from, [&](const ScanProgress& progress) {
            if (progress.bytes - reportedBytes < progressBytes && progress.files % 64 != 0)
                return;
            reportedBytes = progress.bytes;
            post([this, progress] {
                scanText = std::format("Hashed {} files, {}.", progress.files, sizeText(progress.bytes));
            });
        });
        post([this, result = std::move(result)]() mutable {
            scanned(std::move(result));
        });
    });
}

void UploadView::scanned(Result<std::vector<FileEntry>> result) {
    scanning = false;
    scanStop.reset();
    if (!result) {
        uploadError = result.error().message;
        return;
    }
    files = std::move(*result);
    std::vector<Rml::String> found;
    for (const FileEntry& file : files | std::views::filter(isBlend))
        found.push_back(file.path);
    if (found.empty()) {
        uploadError = "The folder has no .blend file.";
        return;
    }
    if (blendPath().empty() || !std::ranges::contains(found, blendPath()))
        blendPath = found.front();
    jobName = RmlKit::Core::utf8(RmlKit::Core::pathFromUtf8(blendPath().c_str()).stem());
    const std::int64_t total = std::ranges::fold_left(files | std::views::transform(&FileEntry::size), std::int64_t{0}, std::plus{});
    scanText = std::format("{} files, {}.", files.size(), sizeText(total));
    blends = std::move(found);
}

void UploadView::toggleUser(const Rml::String& name) {
    chosenUsers.update([&](std::vector<Rml::String>& chosen) {
        if (const auto found = std::ranges::find(chosen, name); found != chosen.end())
            chosen.erase(found);
        else
            chosen.push_back(name);
    });
}

void UploadView::submit() {
    if (files.empty() || uploading() || blendPath().empty() || jobName().empty())
        return;
    if (renderers() == Renderers::Chosen && chosenUsers().empty()) {
        uploadError = "Choose at least one user whose nodes may render the job.";
        return;
    }
    uploadError = "";
    uploading = true;
    uploadProgress = 0.0f;
    uploadText = "Asking the hub which files it needs...";
    std::vector<std::string> hashes = files | std::views::transform(&FileEntry::hash) | std::ranges::to<std::vector>();
    std::ranges::sort(hashes);
    hashes.erase(std::ranges::unique(hashes).begin(), hashes.end());
    client.call<missingBlobs>({std::move(hashes)}, [this, token = std::weak_ptr(alive)](Result<std::vector<std::string>> missing) {
        if (token.expired())
            return;
        if (!missing) {
            failed(missing.error().message);
            return;
        }
        uploadMissing(*missing);
    });
}

void UploadView::failed(const Rml::String& message) {
    upload.reset();
    uploading = false;
    uploadError = message;
}

void UploadView::uploadMissing(const std::vector<std::string>& missing) {
    std::unordered_map<std::string_view, std::size_t> fileOfHash;
    fileOfHash.reserve(files.size());
    for (std::size_t index = 0; index < files.size(); ++index)
        fileOfHash.try_emplace(files[index].hash, index);
    queue.clear();
    queued = 0;
    queuedBytes = 0;
    doneBytes = 0;
    for (const std::string& hash : missing) {
        const auto found = fileOfHash.find(hash);
        if (found == fileOfHash.end()) {
            failed(std::format("The hub asked for the unknown blob {}.", hash));
            return;
        }
        queue.push_back(found->second);
        queuedBytes += files[found->second].size;
    }
    uploadNext();
}

void UploadView::uploadNext() {
    upload.reset();
    if (queued == queue.size()) {
        create();
        return;
    }
    const FileEntry& file = files[queue[queued]];
    showUploadProgress(0);
    upload = std::make_unique<RmlKit::Rpc::BlobUpload>(
        client, file.hash, root / RmlKit::Core::pathFromUtf8(file.path.c_str()),
        [this, token = std::weak_ptr(alive)](Result<void> result) {
            Dispatcher::postUi([this, token, result = std::move(result)]() mutable {
                if (!token.expired())
                    uploaded(std::move(result));
            });
        },
        [this, token = std::weak_ptr(alive)](const std::int64_t sent, std::int64_t) {
            if (!token.expired())
                showUploadProgress(sent);
        });
}

void UploadView::uploaded(Result<void> result) {
    if (!upload)
        return;
    if (!result) {
        failed(std::format("The upload of {} failed: {} Upload again to resume.", files[queue[queued]].path, result.error().message));
        return;
    }
    doneBytes += files[queue[queued]].size;
    ++queued;
    uploadNext();
}

void UploadView::showUploadProgress(const std::int64_t current) {
    const std::int64_t sent = doneBytes + current;
    uploadProgress = queuedBytes > 0 ? static_cast<float>(static_cast<double>(sent) / static_cast<double>(queuedBytes)) : 1.0f;
    uploadText = std::format("Uploading {} of {} files: {} of {}.", std::min(queued + 1, queue.size()), queue.size(), sizeText(sent), sizeText(queuedBytes));
}

void UploadView::create() {
    uploadProgress = 1.0f;
    uploadText = "Creating the job...";
    std::vector<std::string> chosen = renderers() == Renderers::Chosen ? chosenUsers() : std::vector<std::string>{};
    client.call<createJob>({jobName(), files, blendPath(), renderers(), std::move(chosen)}, [this, token = std::weak_ptr(alive)](Result<std::int64_t> job) {
        if (token.expired())
            return;
        if (!job) {
            failed(job.error().message);
            return;
        }
        reset();
        created(*job);
    });
}

}
