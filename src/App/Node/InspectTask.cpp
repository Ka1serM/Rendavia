#include "App/Node/InspectTask.h"

#include <algorithm>
#include <cstdio>
#include <format>
#include <stop_token>
#include <utility>

#include "App/Node/Workspace.h"
#include "RmlKit/UI/Backend/Dispatcher.h"
#include "Shared/Podman/PodmanRunner.h"

namespace Rendavia::Node {

namespace {

using RmlKit::Core::Error;
using RmlKit::Rpc::Done;
using RmlKit::Rpc::Result;
using RmlKit::UI::Dispatcher;

constexpr std::size_t logLimit = 16 * 1024;

std::chrono::seconds heartbeatInterval(std::int64_t leaseSeconds) {
    return std::chrono::seconds(std::clamp<std::int64_t>(leaseSeconds / 4, 1, 5));
}

}

struct InspectTask::Run {
    Run(std::string containerName, std::filesystem::path folder) : runner(std::move(containerName)), workspace(std::move(folder)) {}

    Shared::PodmanRunner runner;
    Workspace workspace;
};

InspectTask::InspectTask(RmlKit::Rpc::Client& client, BlobCache& cache, Inspection inspection, const std::uint32_t memoryMegabytes,
                         std::filesystem::path workFolder, Ended ended)
    : client(client), cache(cache), inspection(std::move(inspection)), memoryMegabytes(memoryMegabytes), ended(std::move(ended)),
      run(std::make_shared<Run>(std::format("rendavia-inspect-{}", this->inspection.jobId), workFolder / std::format("inspect-{}", this->inspection.jobId))) {}

InspectTask::~InspectTask() {
    if (filling)
        cache.cancel();
    if (running)
        Dispatcher::run([run = run](std::stop_token) {
            run->runner.cancel();
        });
}

void InspectTask::start() {
    filling = true;
    nextHeartbeat = std::chrono::steady_clock::now() + heartbeatInterval(inspection.leaseSeconds);
    cache.fill(inspection.files, [weak = std::weak_ptr(self)](Result<void> result) {
        if (const auto task = weak.lock())
            (*task)->filled(std::move(result));
    });
}

void InspectTask::tick(const std::chrono::steady_clock::time_point now) {
    if (reported || now < nextHeartbeat)
        return;
    nextHeartbeat = now + heartbeatInterval(inspection.leaseSeconds);
    client.call<Rendavia::inspectionHeartbeat>({inspection.jobId}, [weak = std::weak_ptr(self)](Result<Done> result) {
        if (result || result.error().code == "disconnected")
            return;
        if (const auto task = weak.lock()) {
            (*task)->leaseLost = true;
            (*task)->abort(result.error());
        }
    });
}

void InspectTask::cancel() {
    abort(Error{"node-stopped", "The node stopped the inspection."});
}

void InspectTask::filled(Result<void> result) {
    filling = false;
    if (!result)
        problem = std::move(result.error());
    if (problem) {
        finishIfDone();
        return;
    }
    inspect();
}

void InspectTask::inspect() {
    if (!Shared::isRenderImage(inspection.imageDigest)) {
        problem = Error{"render-image", "The hub named an image that is not the render image of Rendavia."};
        finishIfDone();
        return;
    }
    running = true;
    std::vector<std::string> arguments = Shared::inspectArguments(
        run->runner.name(),
        {.image = inspection.imageDigest, .workspace = run->workspace.getProject(), .memoryMegabytes = memoryMegabytes, .blendPath = inspection.blendPath});
    Dispatcher::run([weak = std::weak_ptr(self), run = run, files = inspection.files, blobFolder = cache.getFolder(),
                     arguments = std::move(arguments)](std::stop_token stop) {
        const std::stop_callback cancelOnStop(stop, [&run] {
            run->runner.cancel();
        });
        Outcome outcome{.status = 0, .report = {}, .log = {}};
        if (auto prepared = run->workspace.fill(files, blobFolder); !prepared)
            outcome.status = std::unexpected(std::move(prepared.error()));
        else
            outcome.status = run->runner.run(arguments, [&](Shared::OutputStream, std::string_view line) {
                if (line.starts_with(reportMarker)) {
                    outcome.report = line.substr(reportMarker.size());
                    return;
                }
                outcome.log.append(line).push_back('\n');
                if (outcome.log.size() > 2 * logLimit)
                    outcome.log.erase(0, outcome.log.size() - logLimit);
            });
        Dispatcher::postUi([weak, outcome = std::move(outcome)]() mutable {
            if (const auto task = weak.lock())
                (*task)->inspected(std::move(outcome));
        });
    });
}

void InspectTask::inspected(Outcome outcome) {
    running = false;
    log = std::move(outcome.log);
    report = std::move(outcome.report);
    if (!outcome.status)
        problem = problem.value_or(std::move(outcome.status.error()));
    else if (*outcome.status != 0 || report.empty())
        problem = problem.value_or(Error{"inspect-exit", std::format("The inspection exited with code {} and no report.", *outcome.status)});
    finishIfDone();
}

void InspectTask::abort(Error error) {
    if (!problem)
        problem = std::move(error);
    if (filling) {
        cache.cancel();
        filling = false;
    }
    if (running)
        Dispatcher::run([run = run](std::stop_token) {
            run->runner.cancel();
        });
    finishIfDone();
}

void InspectTask::finishIfDone() {
    if (reported || filling || running)
        return;
    reported = true;
    if (leaseLost) {
        ended();
        return;
    }
    auto then = [weak = std::weak_ptr(self), jobId = inspection.jobId](Result<Done> result) {
        if (!result)
            std::fprintf(stderr, "The inspection of job %lld was not reported: %s\n", static_cast<long long>(jobId), result.error().message.c_str());
        if (const auto task = weak.lock())
            (*task)->ended();
    };
    if (!problem) {
        client.call<Rendavia::finishInspection>({inspection.jobId, std::move(report)}, std::move(then));
        return;
    }
    std::string failure = std::move(log);
    failure.append(problem->message);
    client.call<Rendavia::failInspection>({inspection.jobId, std::move(failure)}, std::move(then));
}

}
