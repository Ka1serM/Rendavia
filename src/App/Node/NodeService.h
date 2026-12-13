#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include <RmlUi/Core/Types.h>
#include <SDL3/SDL_video.h>

#include "App/Node/NodeSettings.h"
#include "App/Node/RenderLoop.h"
#include "App/Node/SetupView.h"
#include "RmlKit/Rpc/Client.h"
#include "RmlKit/UI/Backend/Tray.h"
#include "RmlKit/UI/Models/Persisted.h"
#include "RmlKit/UI/Models/Query.h"
#include "RmlKit/UI/Models/State.h"
#include "Shared/Api.h"

namespace Rendavia::Node {

struct NodeKeys {
    std::string secretKey;
    std::string publicKey;
};

struct OfferRow {
    std::int64_t jobId = 0;
    Rml::String owner;
    Rml::String name;
    Rml::String frames;
    bool operator==(const OfferRow&) const = default;
};

struct NodeHost {
    Rml::String appId;
    Rml::String hubUrl;
    SDL_Window* window = nullptr;
    Rml::String gpu;
    std::int64_t vramBytes = 0;
    std::function<void()> quit;
};

class NodeService final {
public:
    NodeService(RmlKit::UI::Scope scope, NodeHost host);
    NodeService(const NodeService&) = delete;
    NodeService& operator=(const NodeService&) = delete;

    bool hideOnClose();
    void useImage(std::string value);

private:
    void turnOn();
    void turnOff();
    void connect();
    void logIn();
    void loggedIn();
    void setPaused(bool paused);
    void showOffers(std::vector<Offer> next);
    void autoAccept();
    bool autoAccepts(const Offer& offer) const;
    void accept(std::int64_t jobId);
    void decline(std::int64_t jobId);
    void report(std::vector<Capability> tested);
    void refreshTray();
    void showWindow();
    void toggleStartWithOs();
    void fail(const RmlKit::Core::Error& error);
    NodeSettings settings() const;

    NodeHost host;
    RmlKit::UI::Persisted<bool> renderHere;
    RmlKit::UI::Persisted<bool> paused;
    RmlKit::UI::Persisted<NodeKeys> keys;
    RmlKit::UI::Persisted<std::int64_t> nodeId;
    RmlKit::UI::Persisted<std::vector<Capability>> capabilities;
    RmlKit::UI::Persisted<std::int32_t> memoryMegabytes;
    RmlKit::UI::Persisted<Rml::String> cacheFolder;
    RmlKit::UI::Persisted<std::int32_t> cacheMegabytes;
    RmlKit::UI::Persisted<std::vector<Rml::String>> autoAcceptUsers;
    RmlKit::UI::Persisted<std::int32_t> autoAcceptFrom;
    RmlKit::UI::Persisted<std::int32_t> autoAcceptUntil;
    RmlKit::UI::State<Rml::String> autoAcceptDraft;
    RmlKit::UI::State<bool> startWithOs;
    RmlKit::UI::State<bool> online;
    RmlKit::UI::State<Rml::String> status;
    RmlKit::UI::State<Rml::String> error;
    RmlKit::UI::State<std::vector<OfferRow>> offerRows;
    std::vector<Offer> offers;
    std::string image;
    RmlKit::UI::Action<Rendavia::registerNode> registering;
    SetupView setup;
    RmlKit::UI::Tray tray;
    std::unique_ptr<RmlKit::Rpc::Client> client;
    std::optional<RenderLoop> loop;
};

}
