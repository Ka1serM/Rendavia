#pragma once

#include <chrono>
#include <cstdint>
#include <deque>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <unordered_set>
#include <vector>

#include "App/Node/BlobCache.h"
#include "RmlKit/Core/StdGaps.h"
#include "RmlKit/Rpc/BlobTransfer.h"
#include "RmlKit/Rpc/Client.h"
#include "Shared/Api.h"

namespace Rendavia::Node {

struct RenderTaskOptions {
    std::uint32_t memoryMegabytes = 0;
    std::filesystem::path workFolder;
};

struct OutputFile {
    std::filesystem::path file;
    std::string relative;
};

struct RenderOutcome {
    RmlKit::Rpc::Result<int> status;
    RmlKit::Rpc::Result<std::vector<OutputFile>> outputs;
    std::string log;
};

std::optional<OutputFile> savedOutput(std::string_view containerPath, const std::filesystem::path& project, const std::filesystem::path& output,
                                      const std::filesystem::path& staging);

class RenderTask final {
public:
    using Ended = std::move_only_function<void()>;

    RenderTask(RmlKit::Rpc::Client& client, BlobCache& cache, Lease lease, RenderTaskOptions options, Ended ended);
    ~RenderTask();
    RenderTask(const RenderTask&) = delete;
    RenderTask& operator=(const RenderTask&) = delete;

    void start();
    void tick(std::chrono::steady_clock::time_point now);
    void cancel();

private:
    struct Run;
    struct ActiveUpload {
        std::unique_ptr<RmlKit::Rpc::BlobUpload> transfer;
        std::uint64_t id = 0;
        OutputFile output;
    };

    void filled(RmlKit::Rpc::Result<void> result);
    void render();
    void saved(OutputFile output);
    void rendered(RenderOutcome outcome);
    void queueUpload(OutputFile output);
    void pumpUploads();
    void uploaded(std::uint64_t id, RmlKit::Rpc::Result<void> result);
    void waitForHub();
    void heartbeatFailed(const RmlKit::Core::Error& error);
    void abort(RmlKit::Core::Error error);
    void stopContainer();
    void finishIfDone();
    void report(RmlKit::Rpc::Result<void> result);

    RmlKit::Rpc::Client& client;
    BlobCache& cache;
    Lease lease;
    RenderTaskOptions options;
    Ended ended;
    std::shared_ptr<Run> run;
    std::deque<OutputFile> queued;
    std::vector<ActiveUpload> active;
    std::unordered_set<std::string> uploadedPaths;
    std::uint64_t nextUploadId = 1;
    std::optional<RmlKit::Core::Error> problem;
    std::string log;
    std::chrono::steady_clock::time_point nextHeartbeat;
    std::int32_t sentFrame = 0;
    std::chrono::steady_clock::time_point retryAt;
    bool filling = false;
    bool rendering = false;
    bool leaseLost = false;
    bool reported = false;
    std::shared_ptr<RenderTask*> self = std::make_shared<RenderTask*>(this);
};

}
