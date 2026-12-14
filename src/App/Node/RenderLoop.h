#pragma once

#include <chrono>
#include <memory>
#include <optional>
#include <thread>

#include "App/Node/BlobCache.h"
#include "App/Node/InspectTask.h"
#include "App/Node/NodeSettings.h"
#include "App/Node/RenderTask.h"
#include "RmlKit/Rpc/Client.h"
#include "Shared/Api.h"

namespace Rendavia::Node {

class RenderLoop final {
public:
    RenderLoop(RmlKit::Rpc::Client& nodeClient, NodeSettings settings);
    ~RenderLoop();
    RenderLoop(const RenderLoop&) = delete;
    RenderLoop& operator=(const RenderLoop&) = delete;

    void start();
    void stop();

private:
    void tick();
    void requestInspection();
    void receivedInspection(RmlKit::Rpc::Result<std::optional<Inspection>> granted);
    void requestTask();
    void received(RmlKit::Rpc::Result<std::optional<Lease>> lease);
    void taskEnded();

    RmlKit::Rpc::Client& client;
    NodeSettings settings;
    BlobCache cache;
    std::unique_ptr<RenderTask> task;
    std::unique_ptr<InspectTask> inspection;
    std::chrono::steady_clock::time_point nextRequest;
    bool running = false;
    bool requesting = false;
    bool cleaning = false;
    std::shared_ptr<RenderLoop*> self = std::make_shared<RenderLoop*>(this);
    std::jthread ticker;
};

}
