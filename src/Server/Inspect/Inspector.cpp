#include "Server/Inspect/Inspector.h"

#include <cstdio>

#include <sys/resource.h>
#include <sys/syscall.h>
#include <unistd.h>

namespace Rendavia::Server {

namespace {

//! Gives the thread the lowest CPU priority and the lowest disk priority of its class, so that the server and its uploads come first.
void lowerPriority() {
    const auto thread = static_cast<id_t>(syscall(SYS_gettid));
    setpriority(PRIO_PROCESS, thread, 19);
    constexpr int ioprioWhoProcess = 1;
    constexpr int ioprioClassBestEffort = 2;
    syscall(SYS_ioprio_set, ioprioWhoProcess, static_cast<int>(thread), (ioprioClassBestEffort << 13) | 7);
}

}

Inspector::Inspector(RmlKit::Rpc::Server& server, Scheduler& scheduler, std::filesystem::path dataFolder)
    : server(server), scheduler(scheduler), blobFolder(std::move(dataFolder) / "blobs"), thread([this](const std::stop_token& stop) {
          run(stop);
      }) {}

void Inspector::inspectWaiting() {
    const auto jobs = scheduler.inspectingJobs();
    if (!jobs) {
        std::fprintf(stderr, "Inspection: %s\n", jobs.error().message.c_str());
        return;
    }
    for (const std::int64_t job : *jobs)
        inspect(job);
}

void Inspector::inspect(const std::int64_t jobId) {
    const auto files = scheduler.inspectionFiles(jobId);
    if (!files) {
        std::fprintf(stderr, "Inspection of job %lld: %s\n", static_cast<long long>(jobId), files.error().message.c_str());
        return;
    }
    if (!*files)
        return;
    Work work{.jobId = jobId, .input = {.blendPath = (*files)->blendPath, .files = {}}};
    for (const FileEntry& file : (*files)->files)
        work.input.files.emplace(file.path, blobFolder / file.hash.substr(0, 2) / file.hash);
    {
        const std::scoped_lock lock(queueMutex);
        queue.push_back(std::move(work));
    }
    queued.notify_one();
}

void Inspector::run(const std::stop_token& stop) {
    lowerPriority();
    while (true) {
        Work work;
        {
            std::unique_lock lock(queueMutex);
            if (!queued.wait(lock, stop, [this] {
                    return !queue.empty();
                }))
                return;
            work = std::move(queue.front());
            queue.pop_front();
        }
        const BlendLimits limits{.deadline = std::chrono::steady_clock::now() + maxSeconds};
        auto report = inspectBlend(work.input, limits);
        if (stop.stop_requested())
            return;
        server.post([this, jobId = work.jobId, report = std::move(report)] {
            finish(jobId, report);
        });
    }
}

void Inspector::finish(const std::int64_t jobId, const std::expected<InspectReport, RmlKit::Core::Error>& report) {
    const auto ended = report ? scheduler.finishInspection(jobId, *report) : scheduler.failInspection(jobId, report.error().message);
    if (!ended)
        std::fprintf(stderr, "Inspection of job %lld: %s\n", static_cast<long long>(jobId), ended.error().message.c_str());
}

}
