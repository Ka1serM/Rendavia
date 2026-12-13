#pragma once

#include <condition_variable>
#include <cstdint>
#include <deque>
#include <expected>
#include <filesystem>
#include <functional>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>

#include "Hub/Database/Database.h"
#include "RmlKit/Core/Error.h"
#include "Shared/Api.h"
#include "Shared/Podman/PodmanRunner.h"

namespace Rendavia::Hub {

std::expected<InspectReport, RmlKit::Core::Error> readReport(std::string_view json);

class Inspector final {
public:
    //! The callback runs on the inspector thread after the status of the job changed.
    using JobChanged = std::function<void(std::int64_t jobId)>;

    Inspector(std::filesystem::path databasePath, std::filesystem::path dataFolder, JobChanged jobChanged);
    ~Inspector();

    Inspector(const Inspector&) = delete;
    Inspector& operator=(const Inspector&) = delete;

    std::expected<void, RmlKit::Core::Error> start();
    void inspect(std::int64_t jobId);

private:
    struct Job {
        std::string blendPath;
        std::string image;
    };

    void work(const std::stop_token& stop);
    std::expected<void, RmlKit::Core::Error> queueUnfinishedJobs();
    void inspectNow(std::int64_t jobId, const std::stop_token& stop);
    std::expected<Job, RmlKit::Core::Error> readJob(std::int64_t jobId);
    std::expected<void, RmlKit::Core::Error> materialize(std::int64_t jobId, const std::filesystem::path& project);
    std::expected<std::string, RmlKit::Core::Error> runInspection(std::int64_t jobId, const std::filesystem::path& project, const Job& job,
                                                                  const std::stop_token& stop);
    void finish(std::int64_t jobId, JobStatus status, std::string_view report);

    std::filesystem::path databasePath;
    std::filesystem::path dataFolder;
    JobChanged jobChanged;
    Database database;
    std::mutex mutex;
    std::condition_variable_any queued;
    std::deque<std::int64_t> queue;
    Shared::PodmanRunner* runner = nullptr;
    std::jthread thread;
};

}
