#pragma once

#include <cstdint>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

#include "Server/Database/Database.h"
#include "Server/Scheduler/Scheduler.h"
#include "Shared/Api.h"

namespace Rendavia::Server {

class JobService final {
public:
    static constexpr std::size_t maxNameLength = 200;
    static constexpr std::size_t maxAddedFiles = 10000;

    JobService(Database& database, Scheduler& scheduler, std::function<std::int64_t()> clock);

    void serve(RmlKit::Rpc::Server& server);
    //! Runs after a job gets new files: when it is made and when the app adds its linked files.
    void onFilesChanged(std::function<void(std::int64_t job)> action);
    //! Runs after a job starts to wait for inspection.
    void onInspecting(std::function<void(std::int64_t job)> action);

    Result<std::int64_t> createJob(const PersonCaller& caller, std::string_view name, const std::vector<FileEntry>& files, std::string_view blendPath,
                                   Renderers renderers, const std::vector<std::string>& chosenUsers);
    Result<std::vector<JobSummary>> myJobs(const PersonCaller& caller);
    Result<std::vector<JobSummary>> allJobs(const AdminCaller& caller);
    Result<JobDetail> job(const PersonCaller& caller, std::int64_t id);
    Result<void> cancelJob(const PersonCaller& caller, std::int64_t id);
    Result<void> resubmitJob(const PersonCaller& caller, std::int64_t id);
    Result<void> renderAnyway(const PersonCaller& caller, std::int64_t id);
    Result<void> addJobFiles(const PersonCaller& caller, std::int64_t id, const std::vector<FileEntry>& files);
    Result<std::vector<std::string>> userNames(const PersonCaller& caller);

private:
    struct Owned {
        std::string owner;
        JobStatus status = JobStatus::Inspecting;
    };

    Result<Owned> visibleJob(const PersonCaller& caller, std::int64_t id);
    Result<bool> retryTasks(std::int64_t id);
    Result<void> insertJob(const PersonCaller& caller, std::string_view name, std::string_view blendPath, Renderers renderers);
    Result<void> insertFile(std::int64_t job, const FileEntry& file);
    Result<std::vector<JobSummary>> summaries(Statement& ids);
    Result<std::string> taskLog(std::int64_t id);
    void announce(std::int64_t id);

    Database& database;
    Scheduler& scheduler;
    std::function<std::int64_t()> clock;
    std::function<void(std::int64_t)> filesChanged;
    std::function<void(std::int64_t)> inspecting;
};

}
