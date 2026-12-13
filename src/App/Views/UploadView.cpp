#include "App/Views/UploadView.h"

#include <algorithm>
#include <array>
#include <cstdio>
#include <format>
#include <ranges>
#include <span>
#include <stop_token>
#include <system_error>
#include <unordered_map>
#include <utility>

#include <RmlUi/Core/Event.h>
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
constexpr std::size_t hashReportFiles = 16;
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

bool isBlend(const std::string_view path) {
    return path.ends_with(".blend");
}

template <typename Cancelled>
Result<std::vector<std::string>> listFiles(const std::filesystem::path& root, const Cancelled& cancelled) {
    std::vector<std::string> paths;
    std::error_code error;
    std::filesystem::recursive_directory_iterator walk(root, error);
    for (; !error && walk != std::filesystem::recursive_directory_iterator(); walk.increment(error)) {
        if (cancelled())
            return RmlKit::Core::cancelled();
        std::error_code typeError;
        if (walk->is_regular_file(typeError))
            paths.push_back(genericUtf8(walk->path().lexically_relative(root)));
    }
    if (error)
        return RmlKit::Core::fail("scan", std::format("The app cannot read the folder {}: {}.", RmlKit::Core::utf8(root), error.message()));
    std::ranges::sort(paths);
    return paths;
}

template <typename Cancelled>
Result<FileEntry> hashFile(const std::filesystem::path& root, const std::string& relative, const std::span<std::uint8_t> buffer, const Cancelled& cancelled) {
    const std::filesystem::path path = root / RmlKit::Core::pathFromUtf8(relative.c_str());
    const RmlKit::Rpc::BlobFile file = RmlKit::Rpc::openBlobFile(path, "rb");
    if (!file)
        return RmlKit::Core::fail("scan", std::format("The app cannot open {}.", relative));
    crypto_blake2b_ctx context;
    crypto_blake2b_init(&context, 32);
    std::int64_t size = 0;
    std::size_t count = 0;
    while ((count = std::fread(buffer.data(), 1, buffer.size(), file.get())) > 0) {
        if (cancelled())
            return RmlKit::Core::cancelled();
        crypto_blake2b_update(&context, buffer.data(), count);
        size += static_cast<std::int64_t>(count);
    }
    if (std::ferror(file.get()))
        return RmlKit::Core::fail("scan", std::format("The app cannot read {}.", relative));
    std::array<std::uint8_t, 32> digest{};
    crypto_blake2b_final(&context, digest.data());
    std::error_code error;
    const std::filesystem::perms permissions = std::filesystem::status(path, error).permissions();
    return FileEntry{
        .path = relative,
        .hash = toHex(digest),
        .size = size,
        .executable = !error && (permissions & std::filesystem::perms::owner_exec) != std::filesystem::perms::none,
    };
}

template <typename Cancelled, typename Report>
Result<std::vector<FileEntry>> hashFiles(const std::filesystem::path& root, const std::span<const std::string> paths, const Cancelled& cancelled,
                                         const Report& report) {
    const std::unique_ptr<std::uint8_t[]> buffer = std::make_unique<std::uint8_t[]>(hashBufferSize);
    std::vector<FileEntry> files;
    files.reserve(paths.size());
    for (const std::string& relative : paths) {
        Result<FileEntry> file = hashFile(root, relative, {buffer.get(), hashBufferSize}, cancelled);
        if (!file)
            return std::unexpected(std::move(file.error()));
        files.push_back(std::move(*file));
        if (files.size() % hashReportFiles == 0)
            report(files.size());
    }
    return files;
}

}

UploadView::UploadView(const RmlKit::UI::Scope scope, RmlKit::UI::Router& router, SDL_Window* window, Created created)
    : router(router), window(window), client(scope.getClient()), created(std::move(created)), step(scope, "uploadStep"), blends(scope, "blends"),
      title(scope, "uploadTitle"), text(scope, "uploadText"), progress(scope, "uploadProgress"), error(scope, "uploadError"),
      renderers(scope, "renderers", "upload-renderers", Renderers::AdminOnly), chosenUsers(scope, "chosenUsers", "upload-chosen-users"),
      users(scope, "uploadUsers"), userChoices(scope, "userChoices", [this] {
          return users().data | std::views::transform([this](const std::string& name) {
                     return UserChoice{name, std::ranges::contains(chosenUsers(), name)};
                 })
                 | std::ranges::to<std::vector>();
      }) {
    RmlKit::UI::Model& model = scope.getModel();
    model.on("pickBlend", [this] {
        pickBlend();
    });
    model.on("pickFolder", [this] {
        pickFolder();
    });
    model.on("dropUpload", [this](Rml::Event& event) {
        open(RmlKit::Core::pathFromUtf8(event.GetParameter<Rml::String>("path", "").c_str()));
    });
    model.on("chooseBlend", [this](const Rml::String& blend) {
        if (step() == UploadStep::Picking)
            choose(blend);
    });
    model.on("setRenderers", [this](const int choice) {
        renderers = static_cast<Renderers>(choice);
        if (renderers() == Renderers::Chosen)
            users.refetch();
    });
    model.on("toggleUser", [this](const Rml::String& name) {
        toggleUser(name);
    });
    model.on("resetUpload", [this] {
        reset();
    });
    model.on("cancelUpload", [this] {
        reset();
        this->router.show("jobs");
    });
}

UploadView::~UploadView() {
    if (workStop)
        workStop->store(true);
}

template <typename Work>
void UploadView::inBackground(Work work) {
    workStop = std::make_shared<std::atomic<bool>>(false);
    Dispatcher::run([stopped = workStop, token = std::weak_ptr(alive), work = std::move(work)](const std::stop_token stop) {
        const auto cancelled = [&] {
            return stopped->load() || stop.stop_requested();
        };
        const auto post = [&](auto action) {
            Dispatcher::postUi([stopped, token, action = std::move(action)]() mutable {
                if (!token.expired() && !stopped->load())
                    action();
            });
        };
        work(cancelled, post);
    });
}

void UploadView::reset() {
    if (workStop)
        workStop->store(true);
    workStop.reset();
    alive = std::make_shared<bool>();
    upload.reset();
    root.clear();
    paths.clear();
    blendPath.clear();
    files.clear();
    queue.clear();
    step = UploadStep::Idle;
    blends = {};
    title = "";
    text = "";
    progress = 0.0f;
    error = "";
}

void UploadView::failed(const Rml::String& message) {
    reset();
    error = message;
}

void UploadView::pickBlend() {
    if (step() != UploadStep::Idle && step() != UploadStep::Picking)
        return;
    RmlKit::UI::FileDialog::openFile(window, blendFilter, {}, [this, token = std::weak_ptr(alive)](const std::filesystem::path& blend) {
        if (!token.expired() && !blend.empty())
            open(blend);
    });
}

void UploadView::pickFolder() {
    if (step() != UploadStep::Idle && step() != UploadStep::Picking)
        return;
    RmlKit::UI::FileDialog::openFolder(window, RmlKit::UI::FolderKind::Replays, {}, [this, token = std::weak_ptr(alive)](const std::filesystem::path& folder) {
        if (!token.expired() && !folder.empty())
            open(folder);
    });
}

void UploadView::open(const std::filesystem::path& path) {
    if (step() != UploadStep::Idle && step() != UploadStep::Picking)
        return;
    if (renderers() == Renderers::Chosen && chosenUsers().empty()) {
        failed("Choose at least one person whose nodes may render the job.");
        return;
    }
    std::error_code statusError;
    const bool folder = std::filesystem::is_directory(path, statusError);
    if (!folder && path.extension() != ".blend") {
        failed("Drop a .blend file or a project folder.");
        return;
    }
    reset();
    root = folder ? path : path.parent_path();
    std::string blend = folder ? std::string{} : RmlKit::Core::utf8(path.filename());
    step = UploadStep::Listing;
    inBackground([this, from = root, blend = std::move(blend)](const auto& cancelled, const auto& post) {
        post([this, result = listFiles(from, cancelled), blend]() mutable {
            listed(std::move(result), blend);
        });
    });
}

void UploadView::listed(Result<std::vector<std::string>> result, const std::string& blend) {
    if (!result) {
        failed(result.error().message);
        return;
    }
    paths = std::move(*result);
    if (!blend.empty()) {
        choose(blend);
        return;
    }
    std::vector<Rml::String> found = paths | std::views::filter(isBlend) | std::ranges::to<std::vector>();
    if (found.empty()) {
        failed("The folder has no .blend file.");
        return;
    }
    if (found.size() == 1) {
        choose(found.front());
        return;
    }
    blends = std::move(found);
    step = UploadStep::Picking;
}

void UploadView::choose(const std::string& blend) {
    if (!std::ranges::binary_search(paths, blend)) {
        failed(std::format("The folder has no file {}.", blend));
        return;
    }
    blendPath = blend;
    blends = {};
    step = UploadStep::Hashing;
    title = "Hashing";
    text = std::format("0 of {} files", paths.size());
    inBackground([this, from = root, list = std::move(paths)](const auto& cancelled, const auto& post) {
        const std::size_t total = list.size();
        Result<std::vector<FileEntry>> result = hashFiles(from, list, cancelled, [&](const std::size_t done) {
            post([this, done, total] {
                text = std::format("{} of {} files", done, total);
            });
        });
        post([this, result = std::move(result)]() mutable {
            hashed(std::move(result));
        });
    });
    paths.clear();
}

void UploadView::hashed(Result<std::vector<FileEntry>> result) {
    if (!result) {
        failed(result.error().message);
        return;
    }
    files = std::move(*result);
    step = UploadStep::Uploading;
    title = "Uploading";
    text = "Asking the hub which files it needs...";
    progress = 0.0f;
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

void UploadView::toggleUser(const Rml::String& name) {
    chosenUsers.update([&](std::vector<std::string>& chosen) {
        if (const auto found = std::ranges::find(chosen, name); found != chosen.end())
            chosen.erase(found);
        else
            chosen.push_back(name);
    });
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
        failed(std::format("The upload of {} failed: {} Drop it again to resume.", files[queue[queued]].path, result.error().message));
        return;
    }
    doneBytes += files[queue[queued]].size;
    ++queued;
    uploadNext();
}

void UploadView::showUploadProgress(const std::int64_t current) {
    const std::int64_t sent = doneBytes + current;
    progress = queuedBytes > 0 ? static_cast<float>(static_cast<double>(sent) / static_cast<double>(queuedBytes)) : 1.0f;
    text = std::format("{} of {}, file {} of {}", sizeText(sent), sizeText(queuedBytes), std::min(queued + 1, queue.size()), queue.size());
}

void UploadView::create() {
    step = UploadStep::Creating;
    title = "Creating job";
    text = "";
    const std::string name = RmlKit::Core::utf8(RmlKit::Core::pathFromUtf8(blendPath.c_str()).stem());
    std::vector<std::string> chosen = renderers() == Renderers::Chosen ? chosenUsers() : std::vector<std::string>{};
    client.call<createJob>({name, files, blendPath, renderers(), std::move(chosen)}, [this, token = std::weak_ptr(alive)](Result<std::int64_t> job) {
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
