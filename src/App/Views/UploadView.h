#pragma once

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>
#include <unordered_set>
#include <vector>

#include <RmlUi/Core/Types.h>
#include <SDL3/SDL_video.h>

#include "App/Views/LinkedFiles.h"
#include "RmlKit/Rpc/BlobTransfer.h"
#include "RmlKit/UI/Models/Query.h"
#include "RmlKit/UI/Models/State.h"
#include "Shared/Api.h"

namespace Rendavia::App {

enum class UploadStep : std::uint8_t { Idle, Hashing, Uploading, Creating, Checking, Searching, Missing };

struct AvailableNodeRow {
    Rml::String id;
    Rml::String name;
    Rml::String owner;
    Rml::String hardware;
    Rml::String status;
    Rml::String tone;
    Rml::String label;

    bool operator==(const AvailableNodeRow&) const = default;
};

//! Uploads one .blend file and adds the missing files that the inspection names; a job that needs a fix gets them from folders the user picks.
class UploadView final {
public:
    using Created = std::move_only_function<void(std::int64_t job)>;

    UploadView(RmlKit::UI::Scope scope, SDL_Window* window, Created created);
    ~UploadView();
    UploadView(const UploadView&) = delete;
    UploadView& operator=(const UploadView&) = delete;

private:
    template <typename Work>
    void inBackground(Work work);

    void reset();
    void pickBlend();
    void fixJob(std::int64_t id);
    void open(const std::filesystem::path& path);
    void hashItems();
    void hashed(RmlKit::Rpc::Result<std::vector<FileEntry>> result);
    void uploadMissing(const std::vector<std::string>& needed);
    void uploadNext();
    void uploaded(RmlKit::Rpc::Result<void> result);
    void showUploadProgress(std::int64_t current);
    void create();
    void addFiles();
    void renderAnyway();
    void check();
    void fetchJob();
    void search();
    void searched(std::vector<LinkedFile> found);
    void pickSearchFolder();
    void failed(const Rml::String& message);

    SDL_Window* window;
    RmlKit::Rpc::Client& client;
    Created created;
    std::filesystem::path blendFolder;
    std::string blendPath;
    std::vector<std::filesystem::path> searchFolders;
    std::vector<LinkedFile> items;
    std::vector<FileEntry> files;
    std::unordered_set<std::string> taken;
    std::vector<MissingPath> missing;
    std::int64_t jobId = 0;
    std::int64_t nodeId = 0;
    std::vector<std::size_t> queue;
    std::size_t queued = 0;
    std::int64_t queuedBytes = 0;
    std::int64_t doneBytes = 0;
    std::unique_ptr<RmlKit::Rpc::BlobUpload> upload;
    std::shared_ptr<std::atomic<bool>> workStop;
    std::shared_ptr<bool> alive = std::make_shared<bool>();

    RmlKit::UI::State<UploadStep> step;
    RmlKit::UI::State<Rml::String> title;
    RmlKit::UI::State<Rml::String> text;
    RmlKit::UI::State<float> progress;
    RmlKit::UI::State<Rml::String> error;
    RmlKit::UI::State<std::vector<Rml::String>> missingFiles;
    RmlKit::UI::Query<Rendavia::availableNodes> availableNodes;
    RmlKit::UI::Derived<std::vector<AvailableNodeRow>> availableNodeRows;
    RmlKit::UI::State<Rml::String> uploadNode;
};

}
