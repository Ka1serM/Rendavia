#pragma once

#include <chrono>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>

#include "App/Node/BlobCache.h"
#include "RmlKit/Core/StdGaps.h"
#include "RmlKit/Rpc/Client.h"
#include "Shared/Api.h"

namespace Rendavia::Node {

//! The line of inspect.py that holds the report, which the node sends to the hub without the marker.
inline constexpr std::string_view reportMarker = "RENDAVIA_REPORT ";

//! Runs inspect.py in the render image on the project of one job, without a GPU and without network, and reports the result to the hub.
class InspectTask final {
public:
    using Ended = std::move_only_function<void()>;

    InspectTask(RmlKit::Rpc::Client& client, BlobCache& cache, Inspection inspection, std::uint32_t memoryMegabytes, std::filesystem::path workFolder,
                Ended ended);
    ~InspectTask();
    InspectTask(const InspectTask&) = delete;
    InspectTask& operator=(const InspectTask&) = delete;

    void start();
    void tick(std::chrono::steady_clock::time_point now);
    void cancel();

private:
    struct Run;
    struct Outcome {
        RmlKit::Rpc::Result<int> status;
        std::string report;
        std::string log;
    };

    void filled(RmlKit::Rpc::Result<void> result);
    void inspect();
    void inspected(Outcome outcome);
    void abort(RmlKit::Core::Error error);
    void finishIfDone();

    RmlKit::Rpc::Client& client;
    BlobCache& cache;
    Inspection inspection;
    std::uint32_t memoryMegabytes = 0;
    Ended ended;
    std::shared_ptr<Run> run;
    std::optional<RmlKit::Core::Error> problem;
    std::string report;
    std::string log;
    std::chrono::steady_clock::time_point nextHeartbeat;
    bool filling = false;
    bool running = false;
    bool leaseLost = false;
    bool reported = false;
    std::shared_ptr<InspectTask*> self = std::make_shared<InspectTask*>(this);
};

}
