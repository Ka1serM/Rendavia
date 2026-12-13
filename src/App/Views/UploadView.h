#pragma once

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

#include <RmlUi/Core/Types.h>
#include <SDL3/SDL_video.h>

#include "RmlKit/Rpc/BlobTransfer.h"
#include "RmlKit/UI/Backend/Router.h"
#include "RmlKit/UI/Models/Query.h"
#include "RmlKit/UI/Models/State.h"
#include "Shared/Api.h"

namespace Rendavia::App {

struct UserChoice {
    Rml::String name;
    bool chosen = false;

    bool operator==(const UserChoice&) const = default;
};

struct ScanProgress {
    std::int64_t files = 0;
    std::int64_t bytes = 0;
};

class UploadView final {
public:
    using Created = std::move_only_function<void(std::int64_t job)>;

    UploadView(RmlKit::UI::Scope scope, RmlKit::UI::Router& router, SDL_Window* window, Created created);
    ~UploadView();
    UploadView(const UploadView&) = delete;
    UploadView& operator=(const UploadView&) = delete;

private:
    void reset();
    void pickFolder();
    void pickBlend();
    void scan(std::filesystem::path folder, std::string blend);
    void scanned(RmlKit::Rpc::Result<std::vector<FileEntry>> result);
    void toggleUser(const Rml::String& name);
    void submit();
    void uploadMissing(const std::vector<std::string>& missing);
    void uploadNext();
    void uploaded(RmlKit::Rpc::Result<void> result);
    void showUploadProgress(std::int64_t current);
    void create();
    void failed(const Rml::String& message);

    RmlKit::UI::Router& router;
    SDL_Window* window;
    RmlKit::Rpc::Client& client;
    Created created;
    std::filesystem::path root;
    std::vector<FileEntry> files;
    std::vector<std::size_t> queue;
    std::size_t queued = 0;
    std::int64_t queuedBytes = 0;
    std::int64_t doneBytes = 0;
    std::unique_ptr<RmlKit::Rpc::BlobUpload> upload;
    std::shared_ptr<std::atomic<bool>> scanStop;
    std::shared_ptr<bool> alive = std::make_shared<bool>();

    RmlKit::UI::State<bool> canPickBlend;
    RmlKit::UI::State<Rml::String> folderName;
    RmlKit::UI::State<bool> scanning;
    RmlKit::UI::State<Rml::String> scanText;
    RmlKit::UI::State<std::vector<Rml::String>> blends;
    RmlKit::UI::State<Rml::String> blendPath;
    RmlKit::UI::State<Rml::String> jobName;
    RmlKit::UI::State<Rendavia::Renderers> renderers;
    RmlKit::UI::Query<Rendavia::userNames> users;
    RmlKit::UI::State<std::vector<Rml::String>> chosenUsers;
    RmlKit::UI::Derived<std::vector<UserChoice>> userChoices;
    RmlKit::UI::State<bool> uploading;
    RmlKit::UI::State<float> uploadProgress;
    RmlKit::UI::State<Rml::String> uploadText;
    RmlKit::UI::State<Rml::String> uploadError;
};

}
