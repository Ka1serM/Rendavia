#include "App/Node/NodeService.h"

#include <algorithm>
#include <array>
#include <cstdlib>
#include <format>
#include <random>
#include <ranges>
#include <span>
#include <utility>

#include <SDL3/SDL_filesystem.h>
#include <SDL3/SDL_time.h>
#include <monocypher.h>

#include "RmlKit/UI/Backend/Autostart.h"
#include "RmlKit/UI/Backend/EmbeddedResources.h"
#include "RmlKit/UI/Models/Model.h"

#if !PLATFORM_WINDOWS
#include <unistd.h>
#endif

namespace Rendavia::Node {

namespace {

std::string hex(const std::span<const std::uint8_t> bytes) {
    constexpr std::string_view digits = "0123456789abcdef";
    std::string text;
    text.reserve(bytes.size() * 2);
    for (const std::uint8_t byte : bytes) {
        text.push_back(digits[byte >> 4]);
        text.push_back(digits[byte & 15]);
    }
    return text;
}

bool unhex(const std::string_view text, const std::span<std::uint8_t> bytes) {
    if (text.size() != bytes.size() * 2)
        return false;
    const auto digit = [](const char character) -> int {
        if (character >= '0' && character <= '9')
            return character - '0';
        if (character >= 'a' && character <= 'f')
            return character - 'a' + 10;
        return -1;
    };
    for (std::size_t index = 0; index < bytes.size(); ++index) {
        const int high = digit(text[index * 2]);
        const int low = digit(text[index * 2 + 1]);
        if (high < 0 || low < 0)
            return false;
        bytes[index] = static_cast<std::uint8_t>(high << 4 | low);
    }
    return true;
}

NodeKeys newKeys() {
    std::array<std::uint8_t, 32> seed{};
    std::random_device device;
    std::ranges::generate(seed, [&device] {
        return static_cast<std::uint8_t>(device());
    });
    std::array<std::uint8_t, 64> secret{};
    std::array<std::uint8_t, 32> publicKey{};
    crypto_eddsa_key_pair(secret.data(), publicKey.data(), seed.data());
    NodeKeys keys{.secretKey = hex(secret), .publicKey = hex(publicKey)};
    crypto_wipe(secret.data(), secret.size());
    return keys;
}

std::string sign(const NodeKeys& keys, const std::string_view message) {
    std::array<std::uint8_t, 64> secret{};
    if (!unhex(keys.secretKey, secret))
        return {};
    std::array<std::uint8_t, 64> signature{};
    crypto_eddsa_sign(signature.data(), secret.data(), reinterpret_cast<const std::uint8_t*>(message.data()), message.size());
    crypto_wipe(secret.data(), secret.size());
    return hex(signature);
}

std::string hostName() {
#if PLATFORM_WINDOWS
    const char* name = std::getenv("COMPUTERNAME");
    return name ? name : "";
#else
    std::array<char, 256> name{};
    if (gethostname(name.data(), name.size()) != 0)
        return {};
    return name.data();
#endif
}

Rml::String defaultCacheFolder(const Rml::String& appId) {
    char* folder = SDL_GetPrefPath("", appId.c_str());
    if (!folder)
        return {};
    Rml::String path = Rml::String(folder) + "cache";
    SDL_free(folder);
    return path;
}

std::optional<int> localHour() {
    SDL_Time now = 0;
    SDL_DateTime local{};
    if (!SDL_GetCurrentTime(&now) || !SDL_TimeToDateTime(now, &local, true))
        return std::nullopt;
    return local.hour;
}

OfferRow offerRow(const Offer& offer) {
    return {.jobId = offer.jobId,
            .owner = offer.owner,
            .name = offer.name,
            .frames = std::format("frames {} to {}", offer.report.frameStart, offer.report.frameEnd)};
}

}

NodeService::NodeService(const RmlKit::UI::Scope scope, NodeHost host)
    : host(std::move(host)), renderHere(scope, "renderHere", "node-render-here", false), keys("node-keys"),
      nodeId(scope, "nodeId", "node-id", 0), memoryMegabytes(scope, "nodeMemory", "node-memory", 16384),
      cacheFolder(scope, "nodeCacheFolder", "node-cache-folder", defaultCacheFolder(this->host.appId)),
      cacheMegabytes(scope, "nodeCacheMegabytes", "node-cache-megabytes", 65536), autoAcceptUsers(scope, "autoAcceptUsers", "node-auto-accept-users"),
      autoAcceptFrom(scope, "autoAcceptFrom", "node-auto-accept-from", 0), autoAcceptUntil(scope, "autoAcceptUntil", "node-auto-accept-until", 0),
      autoAcceptDraft(scope, "autoAcceptDraft"), startWithOs(scope, "startWithOs"), online(scope, "nodeOnline"), status(scope, "nodeStatus", "Off"),
      error(scope, "nodeError"), offerRows(scope, "nodeOffers"), registering(scope, "registeringNode"),
      setup(scope,
            [this](const bool ready) {
                report(ready);
            }),
      tray(RmlKit::UI::EmbeddedResources::read("assets/icon.png"), "Rendavia") {
    if (const auto on = RmlKit::UI::isAutostartOn(this->host.appId))
        startWithOs = *on;
    else
        fail(on.error());
    scope.getClient().on<Rendavia::nodeApproved>([this](const std::int64_t id) {
        if (client && id == nodeId())
            logIn();
    });
    RmlKit::UI::Model& model = scope.getModel();
    model.on("setRenderHere", [this](const bool on) {
        setRenderHere(on);
    });
    model.on("acceptOffer", [this](const std::int64_t jobId) {
        accept(jobId);
    });
    model.on("declineOffer", [this](const std::int64_t jobId) {
        decline(jobId);
    });
    model.on("addAutoAcceptUser", [this] {
        if (autoAcceptDraft().empty() || std::ranges::contains(autoAcceptUsers(), autoAcceptDraft()))
            return;
        autoAcceptUsers.update([this](std::vector<Rml::String>& users) {
            users.push_back(autoAcceptDraft());
        });
        autoAcceptDraft = "";
        autoAccept();
    });
    model.on("removeAutoAcceptUser", [this](const Rml::String& user) {
        autoAcceptUsers.update([&user](std::vector<Rml::String>& users) {
            std::erase(users, user);
        });
    });
    model.on("setStartWithOs", [this](const bool on) {
        setStartWithOs(on);
    });
    refreshTray();
    if (auto shown = tray.show(); !shown)
        fail(shown.error());
    if (renderHere())
        turnOn();
}

bool NodeService::hideOnClose() {
    if (!tray.isShown())
        return false;
    SDL_HideWindow(host.window);
    return true;
}

void NodeService::useImage(std::string value) {
    if (value == image)
        return;
    image = std::move(value);
    if (renderHere())
        setup.check(image);
}

void NodeService::setRenderHere(const bool on) {
    if (on == renderHere())
        return;
    if (on)
        turnOn();
    else
        turnOff();
}

void NodeService::turnOn() {
    error = "";
    if (keys().publicKey.empty())
        keys = newKeys();
    renderHere = true;
    refreshTray();
    if (!image.empty())
        setup.check(image);
    if (nodeId() != 0) {
        connect();
        return;
    }
    status = "Registering";
    registering.run(hostName(), keys().publicKey, host.gpu, host.vramBytes, [this](const std::int64_t id) {
        nodeId = id;
        connect();
    });
}

void NodeService::turnOff() {
    loop.reset();
    client.reset();
    renderHere = false;
    online = false;
    status = "Off";
    showOffers({});
    refreshTray();
}

void NodeService::connect() {
    //! The loop holds the old client, so it goes before the client.
    loop.reset();
    status = "Connecting";
    client = std::make_unique<RmlKit::Rpc::Client>(host.serverUrl);
    client->onOpen([this] {
        logIn();
    });
    client->on<Rendavia::offersChanged>([this](const std::vector<Offer>& next) {
        showOffers(next);
    });
}

void NodeService::logIn() {
    //! A reconnect keeps the loop, so a render goes on while the hub restarts and the node keeps its lease.
    online = false;
    status = "Signing in";
    client->call<Rendavia::nodeChallenge>({nodeId()}, [this](RmlKit::Rpc::Result<std::string> challenge) {
        if (!challenge && challenge.error().code == "not-found")
            nodeId = 0;
        if (!challenge)
            return fail(challenge.error());
        client->call<Rendavia::nodeLogIn>({nodeId(), sign(keys(), *challenge)}, [this](RmlKit::Rpc::Result<RmlKit::Rpc::Done> done) {
            if (!done && done.error().code == "node-not-approved") {
                status = "Waiting for an admin to approve this PC";
                return;
            }
            if (!done)
                return fail(done.error());
            loggedIn();
        });
    });
}

void NodeService::loggedIn() {
    error = "";
    online = true;
    status = "Online";
    report(setupReady);
    //! A node is either on the network and takes jobs or is off it, so it clears a pause from an older version.
    client->call<Rendavia::setPaused>({false}, [this](RmlKit::Rpc::Result<RmlKit::Rpc::Done> done) {
        if (!done)
            fail(done.error());
    });
    if (!loop)
        loop.emplace(*client, settings());
    loop->start();
    client->call<Rendavia::offers>({}, [this](RmlKit::Rpc::Result<std::vector<Offer>> next) {
        if (!next)
            return fail(next.error());
        showOffers(std::move(*next));
    });
}

void NodeService::showOffers(std::vector<Offer> next) {
    offers = std::move(next);
    offerRows = offers | std::views::transform(offerRow) | std::ranges::to<std::vector>();
    refreshTray();
    autoAccept();
}

void NodeService::autoAccept() {
    if (!online())
        return;
    for (const Offer& offer : offers)
        if (autoAccepts(offer))
            accept(offer.jobId);
}

bool NodeService::autoAccepts(const Offer& offer) const {
    if (!std::ranges::contains(autoAcceptUsers(), offer.owner))
        return false;
    const int from = autoAcceptFrom();
    const int until = autoAcceptUntil();
    if (from == until)
        return true;
    const std::optional<int> hour = localHour();
    if (!hour)
        return false;
    if (from < until)
        return *hour >= from && *hour < until;
    return *hour >= from || *hour < until;
}

void NodeService::accept(const std::int64_t jobId) {
    if (!online())
        return;
    client->call<Rendavia::acceptJob>({jobId}, [this](RmlKit::Rpc::Result<RmlKit::Rpc::Done> done) {
        if (!done)
            fail(done.error());
    });
}

void NodeService::decline(const std::int64_t jobId) {
    if (!online())
        return;
    client->call<Rendavia::declineJob>({jobId}, [this](RmlKit::Rpc::Result<RmlKit::Rpc::Done> done) {
        if (!done)
            fail(done.error());
    });
}

//! A PC that passes the setup has an NVIDIA GPU in Podman, and the render image renders these engines on it; a PC that fails it gets no jobs.
void NodeService::report(const bool ready) {
    setupReady = ready;
    if (!online())
        return;
    std::vector<Capability> capabilities;
    if (ready)
        capabilities = {{Engine::Cycles, Device::Optix}, {Engine::Cycles, Device::Cuda}, {Engine::Cycles, Device::Cpu},
                        {Engine::Eevee, Device::Optix},  {Engine::NoorRay, Device::Optix}};
    client->call<Rendavia::reportCapabilities>({std::move(capabilities)}, [this](RmlKit::Rpc::Result<RmlKit::Rpc::Done> done) {
        if (!done)
            fail(done.error());
    });
}

void NodeService::refreshTray() {
    tray.setBadge(static_cast<int>(offers.size()));
    tray.setMenu({{"Open Rendavia",
                   [this] {
                       showWindow();
                   }},
                  {"Render for your friends",
                   [this] {
                       setRenderHere(!renderHere());
                   },
                   renderHere()},
                  {},
                  {"Quit", [this] {
                       host.quit();
                   }}});
}

void NodeService::showWindow() {
    SDL_ShowWindow(host.window);
    SDL_RaiseWindow(host.window);
}

void NodeService::setStartWithOs(const bool on) {
    if (on == startWithOs())
        return;
    if (auto set = RmlKit::UI::setAutostart(host.appId, on); !set)
        return fail(set.error());
    startWithOs = on;
}

void NodeService::fail(const RmlKit::Core::Error& failure) {
    error = failure.message;
}

NodeSettings NodeService::settings() const {
    return {.memoryMegabytes = static_cast<std::uint32_t>(memoryMegabytes()),
            .cacheMegabytes = static_cast<std::uint32_t>(cacheMegabytes()),
            .cacheFolder = cacheFolder()};
}

}
