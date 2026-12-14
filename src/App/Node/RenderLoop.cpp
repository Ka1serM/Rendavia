#include "App/Node/RenderLoop.h"

#include <condition_variable>
#include <cstdio>
#include <mutex>
#include <stop_token>
#include <system_error>
#include <utility>

#include "RmlKit/UI/Backend/Dispatcher.h"

namespace Rendavia::Node {

namespace {

using RmlKit::Rpc::Result;
using RmlKit::UI::Dispatcher;

constexpr auto tickInterval = std::chrono::seconds(1);
constexpr auto idleInterval = std::chrono::seconds(10);

std::filesystem::path workFolder(const NodeSettings& settings) {
    return settings.cacheFolder / "work";
}

}

RenderLoop::RenderLoop(RmlKit::Rpc::Client& nodeClient, NodeSettings settings)
    : client(nodeClient), settings(std::move(settings)),
      cache(nodeClient, this->settings.cacheFolder, static_cast<std::int64_t>(this->settings.cacheMegabytes) * 1024 * 1024) {}

RenderLoop::~RenderLoop() = default;

void RenderLoop::start() {
    running = true;
    nextRequest = {};
    if (!task && !inspection && !cleaning) {
        cleaning = true;
        Dispatcher::run([weak = std::weak_ptr(self), folder = workFolder(settings)](std::stop_token) {
            std::error_code error;
            std::filesystem::remove_all(folder, error);
            if (error)
                std::fprintf(stderr, "Old workspaces stay in %s: %s\n", folder.string().c_str(), error.message().c_str());
            Dispatcher::postUi([weak] {
                if (const auto loop = weak.lock())
                    (*loop)->cleaning = false;
            });
        });
    }
    if (ticker.joinable())
        return;
    ticker = std::jthread([weak = std::weak_ptr(self)](std::stop_token stop) {
        std::mutex mutex;
        std::condition_variable_any wake;
        std::unique_lock lock(mutex);
        while (!wake.wait_for(lock, stop, tickInterval, [] {
            return false;
        }) && !stop.stop_requested())
            Dispatcher::postUi([weak] {
                if (const auto loop = weak.lock())
                    (*loop)->tick();
            });
    });
}

void RenderLoop::stop() {
    running = false;
    if (task)
        task->cancel();
    if (inspection)
        inspection->cancel();
}

void RenderLoop::tick() {
    const auto now = std::chrono::steady_clock::now();
    if (task) {
        task->tick(now);
        return;
    }
    if (inspection) {
        inspection->tick(now);
        return;
    }
    if (running && !requesting && !cleaning && now >= nextRequest)
        requestInspection();
}

//! An inspection comes before a render task, because a job cannot be offered before a node inspected it.
void RenderLoop::requestInspection() {
    requesting = true;
    client.call<Rendavia::nextInspection>({}, [weak = std::weak_ptr(self)](Result<std::optional<Inspection>> granted) {
        if (const auto loop = weak.lock())
            (*loop)->receivedInspection(std::move(granted));
    });
}

void RenderLoop::receivedInspection(Result<std::optional<Inspection>> granted) {
    if (!granted || !*granted || !running) {
        if (!granted)
            std::fprintf(stderr, "No inspection: %s\n", granted.error().message.c_str());
        requestTask();
        return;
    }
    requesting = false;
    inspection = std::make_unique<InspectTask>(client, cache, std::move(**granted), settings.memoryMegabytes, workFolder(settings), [weak = std::weak_ptr(self)] {
        Dispatcher::postUi([weak] {
            if (const auto loop = weak.lock())
                (*loop)->taskEnded();
        });
    });
    inspection->start();
}

void RenderLoop::requestTask() {
    requesting = true;
    client.call<Rendavia::nextTask>({}, [weak = std::weak_ptr(self)](Result<std::optional<Lease>> lease) {
        if (const auto loop = weak.lock())
            (*loop)->received(std::move(lease));
    });
}

void RenderLoop::received(Result<std::optional<Lease>> lease) {
    requesting = false;
    nextRequest = std::chrono::steady_clock::now() + idleInterval;
    if (!lease) {
        std::fprintf(stderr, "No task: %s\n", lease.error().message.c_str());
        return;
    }
    if (!*lease)
        return;
    task = std::make_unique<RenderTask>(client, cache, std::move(**lease), RenderTaskOptions{settings.memoryMegabytes, workFolder(settings)},
                                        [weak = std::weak_ptr(self)] {
                                            Dispatcher::postUi([weak] {
                                                if (const auto loop = weak.lock())
                                                    (*loop)->taskEnded();
                                            });
                                        });
    task->start();
    if (!running)
        task->cancel();
}

void RenderLoop::taskEnded() {
    task.reset();
    inspection.reset();
    nextRequest = {};
}

}
