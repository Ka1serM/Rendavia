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
#include "RmlKit/UI/Models/Persisted.h"
#include "RmlKit/UI/Models/Query.h"
#include "RmlKit/UI/Models/State.h"
#include "Shared/Api.h"

namespace Rendavia::App {

struct UserChoice {
    Rml::String name;
    bool chosen = false;

    bool operator==(const UserChoice&) const = default;
};

enum class UploadStep : std::uint8_t { Idle, Listing, Picking, Hashing, Uploading, Creating };

class UploadView final {
public:
    using Created = std::move_only_function<void(std::int64_t job)>;

    UploadView(RmlKit::UI::Scope scope, RmlKit::UI::Router& router, SDL_Window* window, Created created);
    ~UploadView();
    UploadView(const UploadView&) = delete;
    UploadView& operator=(const UploadView&) = delete;

private:
    template <typename Work>
    void inBackground(Work work);

    void reset();
    void pickBlend();
    void pickFolder();
    void open(const std::filesystem::path& path);
    void listed(RmlKit::Rpc::Result<std::vector<std::string>> result, const std::string& blend);
    void choose(const std::string& blend);
    void hashed(RmlKit::Rpc::Result<std::vector<FileEntry>> result);
    void toggleUser(const Rml::String& name);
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
    std::vector<std::string> paths;
    std::string blendPath;
    std::vector<FileEntry> files;
    std::vector<std::size_t> queue;
    std::size_t queued = 0;
    std::int64_t queuedBytes = 0;
    std::int64_t doneBytes = 0;
    std::unique_ptr<RmlKit::Rpc::BlobUpload> upload;
    std::shared_ptr<std::atomic<bool>> workStop;
    std::shared_ptr<bool> alive = std::make_shared<bool>();

    RmlKit::UI::State<UploadStep> step;
    RmlKit::UI::State<std::vector<Rml::String>> blends;
    RmlKit::UI::State<Rml::String> title;
    RmlKit::UI::State<Rml::String> text;
    RmlKit::UI::State<float> progress;
    RmlKit::UI::State<Rml::String> error;
    RmlKit::UI::Persisted<Renderers> renderers;
    RmlKit::UI::Persisted<std::vector<std::string>> chosenUsers;
    RmlKit::UI::Query<Rendavia::userNames> users;
    RmlKit::UI::Derived<std::vector<UserChoice>> userChoices;
};

}
