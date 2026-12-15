#pragma once

#include <chrono>
#include <memory>
#include <optional>
#include <thread>
#include <vector>

#include "App/Node/BlobCache.h"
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
    //! The server sends the tasks that the node holds whenever the work of the node changes.
    void tasksChanged(const std::vector<std::int64_t>& held);
    //! A running task keeps its GPU; the next task renders on this one.
    void setGpu(std::optional<Gpu> gpu);

private:
    void tick();
    void wantTask();
    void requestTask();
    void received(RmlKit::Rpc::Result<std::optional<Lease>> lease);
    void taskEnded();

    RmlKit::Rpc::Client& client;
    NodeSettings settings;
    BlobCache cache;
    std::unique_ptr<RenderTask> task;
    bool wanted = false;
    bool running = false;
    bool requesting = false;
    bool cleaning = false;
    std::shared_ptr<RenderLoop*> self = std::make_shared<RenderLoop*>(this);
    std::jthread ticker;
};

}
