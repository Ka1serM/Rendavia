#include "App/Views/UploadView.h"

#include <algorithm>
#include <array>
#include <charconv>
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
constexpr std::size_t maxShownMissing = 50;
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

template <typename Cancelled>
Result<FileEntry> hashFile(const std::filesystem::path& path, const std::string& relative, const std::span<std::uint8_t> buffer, const Cancelled& cancelled) {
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

AvailableNodeRow toAvailableNodeRow(const NodeInfo& node) {
    constexpr double gibibyte = 1024.0 * 1024.0 * 1024.0;
    const auto [status, tone] = !node.online  ? std::pair{"Offline", "outline"}
                                : node.busy   ? std::pair{"Busy", "warning"}
                                : node.paused ? std::pair{"Paused", "outline"}
                                              : std::pair{"Online", "success"};
    return {
        .id = std::to_string(node.id),
        .name = node.name,
        .owner = node.owner,
        .hardware = std::format("{}, {:.0f} GB", node.gpu, static_cast<double>(node.vramBytes) / gibibyte),
        .status = status,
        .tone = tone,
        .label = std::format("{} of {} ({})", node.name, node.owner, status),
    };
}

template <typename Cancelled, typename Report>
Result<std::vector<FileEntry>> hashFiles(const std::span<const LinkedFile> items, const Cancelled& cancelled, const Report& report) {
    const std::unique_ptr<std::uint8_t[]> buffer = std::make_unique<std::uint8_t[]>(hashBufferSize);
    std::vector<FileEntry> files;
    files.reserve(items.size());
    for (const LinkedFile& item : items) {
        Result<FileEntry> file = hashFile(item.local, item.path, {buffer.get(), hashBufferSize}, cancelled);
        if (!file)
            return std::unexpected(std::move(file.error()));
        files.push_back(std::move(*file));
        if (files.size() % hashReportFiles == 0)
            report(files.size());
    }
    return files;
}

}

UploadView::UploadView(const RmlKit::UI::Scope scope, SDL_Window* window, Created created)
    : window(window), client(scope.getClient()), created(std::move(created)), step(scope, "uploadStep"), title(scope, "uploadTitle"), text(scope, "uploadText"),
      progress(scope, "uploadProgress"), error(scope, "uploadError"), missingFiles(scope, "missingFiles"), availableNodes(scope, "availableNodes"),
      availableNodeRows(scope, "availableNodeRows",
                        [this] {
                            return availableNodes().data | std::views::transform(toAvailableNodeRow) | std::ranges::to<std::vector>();
                        }),
      uploadNode(scope, "uploadNode") {
    availableNodes.follow<availableNodesChanged>();
    RmlKit::UI::Model& model = scope.getModel();
    model.on("pickBlend", [this] {
        pickBlend();
    });
    model.on("dropUpload", [this](Rml::Event& event) {
        open(RmlKit::Core::pathFromUtf8(event.GetParameter<Rml::String>("path", "").c_str()));
    });
    model.on("addMissingFiles", [this](const std::int64_t id) {
        fixJob(id);
    });
    model.on("searchFolder", [this] {
        pickSearchFolder();
    });
    model.on("renderUploadAnyway", [this] {
        renderAnyway();
    });
    model.on("resetUpload", [this] {
        reset();
    });
    client.on<jobChanged>([this](const JobSummary& changed) {
        if (step() == UploadStep::Checking && changed.id == jobId && changed.status != JobStatus::Inspecting)
            fetchJob();
    });
    client.onSession([this] {
        uploadNode = "";
        if (step() == UploadStep::Checking)
            fetchJob();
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
    blendFolder.clear();
    blendPath.clear();
    searchFolders.clear();
    items.clear();
    files.clear();
    taken.clear();
    missing.clear();
    queue.clear();
    jobId = 0;
    nodeId = 0;
    step = UploadStep::Idle;
    title = "";
    text = "";
    progress = 0.0f;
    error = "";
    missingFiles.set({});
}

void UploadView::failed(const Rml::String& message) {
    reset();
    error = message;
}

void UploadView::pickBlend() {
    if (step() != UploadStep::Idle)
        return;
    RmlKit::UI::FileDialog::openFile(window, blendFilter, {}, [this, token = std::weak_ptr(alive)](const std::filesystem::path& blend) {
        if (!token.expired() && !blend.empty())
            open(blend);
    });
}

//! The app does not know the .blend folder of an older job, so it finds the files only in the folders that the user chooses.
void UploadView::fixJob(const std::int64_t id) {
    if (step() != UploadStep::Idle && step() != UploadStep::Missing)
        return;
    reset();
    jobId = id;
    step = UploadStep::Checking;
    title = "Reading the check of the job";
    fetchJob();
}

void UploadView::open(const std::filesystem::path& path) {
    if (step() != UploadStep::Idle)
        return;
    std::error_code statusError;
    if (path.extension() != ".blend" || !std::filesystem::is_regular_file(path, statusError)) {
        failed("Drop a .blend file. The app finds the files that it uses.");
        return;
    }
    const Rml::String chosen = uploadNode();
    std::int64_t node = 0;
    if (std::from_chars(chosen.data(), chosen.data() + chosen.size(), node).ec != std::errc{} || node == 0) {
        failed("Choose the node that renders the job.");
        return;
    }
    reset();
    nodeId = node;
    blendFolder = path.parent_path();
    blendPath = RmlKit::Core::utf8(path.filename());
    items = {{.local = path, .path = blendPath}};
    hashItems();
}

void UploadView::hashItems() {
    step = UploadStep::Hashing;
    title = "Hashing";
    text = std::format("0 of {} files", items.size());
    inBackground([this, list = items](const auto& cancelled, const auto& post) {
        const std::size_t total = list.size();
        Result<std::vector<FileEntry>> result = hashFiles(list, cancelled, [&](const std::size_t done) {
            post([this, done, total] {
                text = std::format("{} of {} files", done, total);
            });
        });
        post([this, result = std::move(result)]() mutable {
            hashed(std::move(result));
        });
    });
}

void UploadView::hashed(Result<std::vector<FileEntry>> result) {
    if (!result) {
        failed(result.error().message);
        return;
    }
    files = std::move(*result);
    step = UploadStep::Uploading;
    title = "Uploading";
    text = "Asking the server which files it needs";
    progress = 0.0f;
    std::vector<std::string> hashes = files | std::views::transform(&FileEntry::hash) | std::ranges::to<std::vector>();
    std::ranges::sort(hashes);
    hashes.erase(std::ranges::unique(hashes).begin(), hashes.end());
    client.call<missingBlobs>({std::move(hashes)}, [this, token = std::weak_ptr(alive)](Result<std::vector<std::string>> needed) {
        if (token.expired())
            return;
        if (!needed) {
            failed(needed.error().message);
            return;
        }
        uploadMissing(*needed);
    });
}

void UploadView::uploadMissing(const std::vector<std::string>& needed) {
    std::unordered_map<std::string_view, std::size_t> fileOfHash;
    fileOfHash.reserve(files.size());
    for (std::size_t index = 0; index < files.size(); ++index)
        fileOfHash.try_emplace(files[index].hash, index);
    queue.clear();
    queued = 0;
    queuedBytes = 0;
    doneBytes = 0;
    for (const std::string& hash : needed) {
        const auto found = fileOfHash.find(hash);
        if (found == fileOfHash.end()) {
            failed(std::format("The server asked for the unknown blob {}.", hash));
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
        if (jobId == 0)
            create();
        else
            addFiles();
        return;
    }
    showUploadProgress(0);
    upload = std::make_unique<RmlKit::Rpc::BlobUpload>(
        client, files[queue[queued]].hash, items[queue[queued]].local,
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
        failed(std::format("The upload of {} failed: {} Drop the file again to resume.", files[queue[queued]].path, result.error().message));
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
    client.call<createJob>({name, files, blendPath, nodeId}, [this, token = std::weak_ptr(alive)](Result<std::int64_t> job) {
        if (token.expired())
            return;
        if (!job) {
            failed(job.error().message);
            return;
        }
        jobId = *job;
        created(jobId);
        check();
    });
}

void UploadView::addFiles() {
    step = UploadStep::Creating;
    title = "Adding the linked files";
    text = "";
    client.call<addJobFiles>({jobId, files}, [this, token = std::weak_ptr(alive)](Result<RmlKit::Rpc::Done> added) {
        if (token.expired())
            return;
        if (!added) {
            failed(added.error().message);
            return;
        }
        check();
    });
}

void UploadView::renderAnyway() {
    if (step() != UploadStep::Missing)
        return;
    client.call<Rendavia::renderAnyway>({jobId}, [this, token = std::weak_ptr(alive)](Result<RmlKit::Rpc::Done> forced) {
        if (token.expired())
            return;
        if (!forced) {
            failed(forced.error().message);
            return;
        }
        reset();
    });
}

//! A node inspects the job and names the files that the scene uses but the job does not have.
void UploadView::check() {
    for (const FileEntry& file : files)
        taken.insert(file.path);
    items.clear();
    files.clear();
    step = UploadStep::Checking;
    title = "Checking the file";
    text = "The server looks for the files that the scene uses.";
    fetchJob();
}

void UploadView::fetchJob() {
    client.call<job>({jobId}, [this, token = std::weak_ptr(alive)](Result<JobDetail> detail) {
        if (token.expired() || step() != UploadStep::Checking)
            return;
        if (!detail) {
            failed(detail.error().message);
            return;
        }
        if (detail->summary.status == JobStatus::Inspecting)
            return;
        if (detail->summary.status != JobStatus::NeedsFix) {
            reset();
            return;
        }
        missing = std::move(detail->report.missing);
        search();
    });
}

void UploadView::search() {
    step = UploadStep::Searching;
    title = "Looking for the linked files";
    text = std::format("{} files are not in the job yet", missing.size());
    inBackground([this, wanted = missing, folder = blendFolder, folders = searchFolders, used = taken](const auto& cancelled, const auto& post) {
        std::vector<LinkedFile> found = findLinkedFiles(wanted, folder, folders, used, cancelled);
        post([this, found = std::move(found)]() mutable {
            searched(std::move(found));
        });
    });
}

void UploadView::searched(std::vector<LinkedFile> found) {
    if (!found.empty()) {
        items = std::move(found);
        hashItems();
        return;
    }
    step = UploadStep::Missing;
    title = missing.size() == 1 ? "1 linked file is missing" : std::format("{} linked files are missing", missing.size());
    text = searchFolders.empty() ? "Choose a folder that holds them. The app looks in all its subfolders, and takes all frames of a sequence."
                                 : "The chosen folders do not hold them. Choose another folder, or keep the job as it is.";
    missingFiles = missing | std::views::transform(&MissingPath::path) | std::views::take(maxShownMissing) | std::ranges::to<std::vector<Rml::String>>();
}

void UploadView::pickSearchFolder() {
    if (step() != UploadStep::Missing)
        return;
    RmlKit::UI::FileDialog::openFolder(window, RmlKit::UI::FolderKind::Replays, {}, [this, token = std::weak_ptr(alive)](const std::filesystem::path& folder) {
        if (token.expired() || folder.empty() || step() != UploadStep::Missing)
            return;
        searchFolders.push_back(folder);
        search();
    });
}

}
