#include "App/Node/RenderLoop.h"

#include <algorithm>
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
    wanted = true;
    if (!task && !cleaning) {
        cleaning = true;
        Dispatcher::run([weak = std::weak_ptr(self), folder = workFolder(settings)](std::stop_token) {
            std::error_code error;
            std::filesystem::remove_all(folder, error);
            if (error)
                std::fprintf(stderr, "Old workspaces stay in %s: %s\n", folder.string().c_str(), error.message().c_str());
            Dispatcher::postUi([weak] {
                if (const auto loop = weak.lock()) {
                    (*loop)->cleaning = false;
                    (*loop)->requestTask();
                }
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
}

void RenderLoop::tasksChanged(const std::vector<std::int64_t>& held) {
    if (!task) {
        wantTask();
        return;
    }
    if (std::ranges::find(held, task->getTaskId()) == held.end())
        task->loseLease({"lease-lost", "The server gave the task to another node or stopped its job."});
}

void RenderLoop::setGpu(std::optional<Gpu> gpu) {
    settings.gpu = std::move(gpu);
    requestTask();
}

void RenderLoop::tick() {
    if (task)
        task->tick(std::chrono::steady_clock::now());
}

void RenderLoop::wantTask() {
    wanted = true;
    requestTask();
}

void RenderLoop::requestTask() {
    if (!running || !wanted || task || requesting || cleaning || !settings.gpu)
        return;
    wanted = false;
    requesting = true;
    client.call<Rendavia::nextTask>({}, [weak = std::weak_ptr(self)](Result<std::optional<Lease>> lease) {
        if (const auto loop = weak.lock())
            (*loop)->received(std::move(lease));
    });
}

void RenderLoop::received(Result<std::optional<Lease>> lease) {
    requesting = false;
    if (!lease) {
        std::fprintf(stderr, "No task: %s\n", lease.error().message.c_str());
        return;
    }
    if (!*lease) {
        requestTask();
        return;
    }
    if (!settings.gpu) {
        client.call<Rendavia::failTask>({(*lease)->taskId, "The setup of this PC failed while the server gave it the task."},
                                        [](Result<RmlKit::Rpc::Done> done) {
                                            if (!done)
                                                std::fprintf(stderr, "The task does not go back: %s\n", done.error().message.c_str());
                                        });
        return;
    }
    task = std::make_unique<RenderTask>(client, cache, std::move(**lease),
                                        RenderTaskOptions{settings.memoryMegabytes, workFolder(settings), settings.dataFolder, *settings.gpu},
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
    wantTask();
}

}
