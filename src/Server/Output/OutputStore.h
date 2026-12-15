#pragma once

#include <array>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <filesystem>
#include <functional>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>

#include "RmlKit/Rpc/Http.h"
#include "RmlKit/Rpc/Server.h"
#include "Server/Database/Database.h"
#include "Shared/Api.h"

namespace Rendavia::Server {

class Scheduler;

//! Has its own database connection behind a mutex, because the blob commit runs on a worker thread.
class OutputStore final {
public:
    template <typename T>
    using Result = RmlKit::Rpc::Result<T>;
    using PersonCaller = RmlKit::Rpc::Authorized<Role::User, Role::Admin>;

    static constexpr std::int64_t linkSeconds = 600;

    OutputStore(RmlKit::Rpc::Server& server, Scheduler& scheduler, std::filesystem::path dataFolder, std::string origin, std::function<std::int64_t()> clock);
    ~OutputStore();

    OutputStore(const OutputStore&) = delete;
    OutputStore& operator=(const OutputStore&) = delete;

    Result<void> open(const std::string& databasePath, const std::filesystem::path& keyFile);
    Result<void> serve();

    Result<std::filesystem::path> uploadTarget(std::int64_t nodeId, std::string_view key, std::int64_t size);
    Result<void> commit(std::int64_t nodeId, std::string_view key, const std::filesystem::path& tempFile);
    Result<std::string> downloadLink(const PersonCaller& caller, std::int64_t jobId, std::string_view file);
    Result<RmlKit::Rpc::Download> download(std::string_view token);
    void pack(std::int64_t jobId);
    Result<void> removeJob(std::int64_t jobId);
    Result<void> linkFiles(std::int64_t jobId);

private:
    struct OutputKey {
        std::int64_t job = 0;
        std::string path;
        std::string lease;
    };

    Result<OutputKey> leasedOutput(std::int64_t nodeId, std::string_view key);
    std::string sign(std::string_view payload) const;
    Result<void> writeZip(std::int64_t jobId, const std::stop_token& stop);
    Result<RmlKit::Rpc::Download> sourceZip(std::int64_t jobId);
    void finishPacking(std::int64_t jobId, JobStatus status);
    void work(const std::stop_token& stop);

    RmlKit::Rpc::Server& server;
    Scheduler& scheduler;
    std::filesystem::path dataFolder;
    std::int64_t clockStart = 0;
    std::string origin;
    std::function<std::int64_t()> clock;
    std::array<std::uint8_t, 64> key{};
    std::size_t keySize = 0;
    std::mutex databaseMutex;
    Database database;
    std::mutex queueMutex;
    std::condition_variable_any queued;
    std::deque<std::int64_t> queue;
    std::jthread thread;
};

}
