#pragma once

#include <condition_variable>
#include <cstdint>
#include <deque>
#include <filesystem>
#include <mutex>
#include <stop_token>
#include <thread>

#include "RmlKit/Rpc/Server.h"
#include "Server/Inspect/BlendInspection.h"
#include "Server/Scheduler/Scheduler.h"

namespace Rendavia::Server {

//! Checks the blend files of new jobs on the server, one job at a time on one thread of the lowest priority.
class Inspector final {
public:
    static constexpr std::chrono::seconds maxSeconds{20};

    Inspector(RmlKit::Rpc::Server& server, Scheduler& scheduler, std::filesystem::path dataFolder);

    //! Queues every job that waits for inspection, as after a restart of the server.
    void inspectWaiting();
    void inspect(std::int64_t jobId);

private:
    struct Work {
        std::int64_t jobId = 0;
        InspectInput input;
    };

    void run(const std::stop_token& stop);
    void finish(std::int64_t jobId, const std::expected<InspectReport, RmlKit::Core::Error>& report);

    RmlKit::Rpc::Server& server;
    Scheduler& scheduler;
    std::filesystem::path blobFolder;
    std::mutex queueMutex;
    std::condition_variable_any queued;
    std::deque<Work> queue;
    std::jthread thread;
};

}
