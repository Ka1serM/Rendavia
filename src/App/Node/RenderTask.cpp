#include "App/Node/RenderTask.h"

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <format>
#include <stop_token>
#include <utility>

#include "App/Node/BlenderInstall.h"
#include "App/Node/Progress.h"
#include "App/Node/Sandbox.h"
#include "App/Node/Workspace.h"
#include "RmlKit/Core/Utf8Path.h"
#include "RmlKit/UI/Backend/Dispatcher.h"
#include "RmlKit/UI/Backend/EmbeddedResources.h"

namespace Rendavia::Node {

namespace {

using RmlKit::Core::Error;
using RmlKit::Core::fail;
using RmlKit::Rpc::Done;
using RmlKit::Rpc::Result;
using RmlKit::UI::Dispatcher;

constexpr std::size_t logLimit = 16 * 1024;
constexpr std::size_t uploadWindow = 4;
constexpr auto retryDelay = std::chrono::seconds(2);
//! Blender prints a line for each few samples, so a render that prints nothing for this long hangs and gives the node back.
constexpr auto silenceLimit = std::chrono::minutes(30);

//! After the server restarts, calls fail until the node has logged in again, but the lease of the node stays in the database.
bool waitsForServer(const Error& error) {
    return error.code == "disconnected" || error.code == "unauthorized";
}

void appendTail(std::string& tail, std::string_view line) {
    tail.append(line).push_back('\n');
    if (tail.size() > 2 * logLimit)
        tail.erase(0, tail.size() - logLimit);
}

std::string lastBytes(std::string text) {
    if (text.size() > logLimit)
        text.erase(0, text.size() - logLimit);
    return text;
}

Result<std::vector<OutputFile>> collectOutputs(const Workspace& workspace) {
    auto written = listFiles(workspace.getOutput());
    if (!written)
        return std::unexpected(written.error());
    auto changed = workspace.changedFiles();
    if (!changed)
        return std::unexpected(changed.error());
    std::vector<OutputFile> outputs;
    outputs.reserve(written->size() + changed->size());
    for (FileStamp& file : *written)
        outputs.push_back({workspace.getOutput() / RmlKit::Core::pathFromUtf8(file.path.c_str()), std::move(file.path)});
    for (std::string& path : *changed)
        outputs.push_back({workspace.getProject() / RmlKit::Core::pathFromUtf8(path.c_str()), std::move(path)});
    return outputs;
}

}

struct RenderTask::Run {
    explicit Run(std::filesystem::path folder) : workspace(std::move(folder)) {}

    Sandbox sandbox;
    Workspace workspace;
    std::atomic<std::int32_t> frame = 0;
    std::atomic<std::chrono::steady_clock::rep> heardAt = std::chrono::steady_clock::now().time_since_epoch().count();
};

std::optional<OutputFile> savedOutput(std::string_view savedPath, const std::filesystem::path& project, const std::filesystem::path& output,
                                      const std::filesystem::path& staging) {
    const std::filesystem::path saved = RmlKit::Core::pathFromUtf8(std::string(savedPath).c_str());
    for (const std::filesystem::path* root : {&output, &project}) {
        const std::filesystem::path relative = saved.lexically_relative(*root);
        if (!isSafeRelative(relative))
            continue;
        std::filesystem::path copy = staging / relative;
        if (!copyContained(*root, relative, copy))
            return std::nullopt;
        return OutputFile{std::move(copy), RmlKit::Core::utf8(relative.generic_u8string())};
    }
    return std::nullopt;
}

RenderTask::RenderTask(RmlKit::Rpc::Client& client, BlobCache& cache, Lease lease, RenderTaskOptions options, Ended ended)
    : client(client), cache(cache), lease(std::move(lease)), options(std::move(options)), ended(std::move(ended)),
      run(std::make_shared<Run>(this->options.workFolder / std::to_string(this->lease.taskId))) {}

RenderTask::~RenderTask() {
    if (filling)
        cache.cancel();
    stopBlender();
}

void RenderTask::start() {
    filling = true;
    cache.fill(lease.files, [weak = std::weak_ptr(self)](Result<void> result) {
        if (const auto task = weak.lock())
            (*task)->filled(std::move(result));
    });
}

void RenderTask::tick(std::chrono::steady_clock::time_point now) {
    if (rendering && !problem && now - std::chrono::steady_clock::time_point(std::chrono::steady_clock::duration(run->heardAt.load())) > silenceLimit)
        abort(Error{"render-silent", "Blender printed nothing for 30 minutes."});
    if (now >= retryAt) {
        pumpUploads();
        finishIfDone();
    }
    const std::int32_t frame = run->frame.load();
    if (reported || frame == sentFrame)
        return;
    sentFrame = frame;
    client.call<Rendavia::reportFrame>({lease.taskId, frame}, [weak = std::weak_ptr(self)](Result<Done> result) {
        if (result)
            return;
        if (const auto task = weak.lock())
            (*task)->frameNotReported(result.error());
    });
}

void RenderTask::cancel() {
    abort(Error{"node-stopped", "The node stopped the task."});
}

void RenderTask::filled(Result<void> result) {
    filling = false;
    if (!result)
        problem = std::move(result.error());
    if (problem) {
        finishIfDone();
        return;
    }
    render();
}

void RenderTask::render() {
    rendering = true;
    run->frame = lease.frameStart;
    run->heardAt = std::chrono::steady_clock::now().time_since_epoch().count();
    std::vector<std::string> arguments = renderArguments({.project = run->workspace.getProject(),
                                                          .output = run->workspace.getOutput(),
                                                          .blendPath = lease.blendPath,
                                                          .startFrame = lease.frameStart,
                                                          .endFrame = lease.frameEnd,
                                                          .device = lease.device},
                                                         RmlKit::UI::EmbeddedResources::read("Blender/paths.py"));
    Dispatcher::run([weak = std::weak_ptr(self), run = run, files = lease.files, blobFolder = cache.getFolder(), blender = BlenderInstall(options.dataFolder),
                     memoryMegabytes = options.memoryMegabytes, gpu = options.gpu, arguments = std::move(arguments)](std::stop_token stop) mutable {
        const std::stop_callback cancelOnStop(stop, [&run] {
            run->sandbox.cancel();
        });
        RenderOutcome outcome{.status = 0, .outputs = {}, .log = {}};
        auto prepared = run->workspace.fill(files, blobFolder).and_then([&] {
            return blender.command(std::move(arguments), run->workspace.getFolder(), run->workspace.getProject(), memoryMegabytes, std::move(gpu));
        });
        if (!prepared) {
            outcome.status = std::unexpected(std::move(prepared.error()));
        } else {
            outcome.status = run->sandbox.run(*prepared, [&](std::string_view line) {
                run->heardAt = std::chrono::steady_clock::now().time_since_epoch().count();
                appendTail(outcome.log, line);
                const ProgressLine progress = parseProgressLine(line);
                if (progress.frame)
                    run->frame = *progress.frame;
                if (!progress.saved)
                    return;
                std::optional<OutputFile> output =
                    savedOutput(*progress.saved, run->workspace.getProject(), run->workspace.getOutput(), run->workspace.getOutput().parent_path() / "staged");
                if (!output)
                    return;
                Dispatcher::postUi([weak, output = std::move(*output)]() mutable {
                    if (const auto task = weak.lock())
                        (*task)->saved(std::move(output));
                });
            });
            outcome.outputs = collectOutputs(run->workspace);
        }
        outcome.log = lastBytes(std::move(outcome.log));
        Dispatcher::postUi([weak, outcome = std::move(outcome)]() mutable {
            if (const auto task = weak.lock())
                (*task)->rendered(std::move(outcome));
        });
    });
}

void RenderTask::saved(OutputFile output) {
    if (problem)
        return;
    queueUpload(std::move(output));
    pumpUploads();
}

void RenderTask::rendered(RenderOutcome outcome) {
    rendering = false;
    log = std::move(outcome.log);
    if (!outcome.status)
        problem = problem.value_or(std::move(outcome.status.error()));
    else if (*outcome.status != 0)
        problem = problem.value_or(Error{"render-exit", std::format("Blender exited with code {}.", *outcome.status)});
    else if (!outcome.outputs)
        problem = problem.value_or(std::move(outcome.outputs.error()));
    if (problem) {
        queued.clear();
        active.clear();
        finishIfDone();
        return;
    }
    for (OutputFile& output : *outcome.outputs)
        queueUpload(std::move(output));
    pumpUploads();
    finishIfDone();
}

void RenderTask::queueUpload(OutputFile output) {
    if (uploadedPaths.insert(output.relative).second)
        queued.push_back(std::move(output));
}

void RenderTask::pumpUploads() {
    if (std::chrono::steady_clock::now() < retryAt)
        return;
    while (active.size() < uploadWindow && !queued.empty()) {
        const OutputFile output = std::move(queued.front());
        queued.pop_front();
        const std::uint64_t id = nextUploadId++;
        auto done = [weak = std::weak_ptr(self), id](Result<void> result) {
            Dispatcher::postUi([weak, id, result = std::move(result)]() mutable {
                if (const auto task = weak.lock())
                    (*task)->uploaded(id, std::move(result));
            });
        };
        active.push_back(
            {std::make_unique<RmlKit::Rpc::BlobUpload>(client, std::format("job/{}/{}", lease.jobId, output.relative), output.file, std::move(done)), id,
             output});
    }
}

void RenderTask::uploaded(std::uint64_t id, Result<void> result) {
    const auto upload = std::ranges::find(active, id, &ActiveUpload::id);
    if (upload == active.end())
        return;
    OutputFile output = std::move(upload->output);
    active.erase(upload);
    if (!result && waitsForServer(result.error()) && !problem) {
        queued.push_front(std::move(output));
        waitForServer();
        return;
    }
    if (!result) {
        abort(std::move(result.error()));
        return;
    }
    pumpUploads();
    finishIfDone();
}

void RenderTask::waitForServer() {
    retryAt = std::chrono::steady_clock::now() + retryDelay;
}

void RenderTask::frameNotReported(const Error& error) {
    if (!waitsForServer(error)) {
        loseLease(error);
        return;
    }
    sentFrame = 0;
}

void RenderTask::loseLease(Error error) {
    leaseLost = true;
    abort(std::move(error));
}

void RenderTask::abort(Error error) {
    if (!problem)
        problem = std::move(error);
    queued.clear();
    active.clear();
    if (filling) {
        cache.cancel();
        filling = false;
    }
    stopBlender();
    finishIfDone();
}

void RenderTask::stopBlender() {
    if (rendering)
        run->sandbox.cancel();
}

void RenderTask::finishIfDone() {
    if (reported || filling || rendering || !queued.empty() || !active.empty() || std::chrono::steady_clock::now() < retryAt)
        return;
    reported = true;
    if (leaseLost) {
        ended();
        return;
    }
    auto then = [weak = std::weak_ptr(self)](Result<Done> result) {
        if (const auto task = weak.lock())
            (*task)->report(result ? Result<void>() : std::unexpected(std::move(result.error())));
    };
    if (!problem) {
        client.call<Rendavia::finishTask>({lease.taskId}, std::move(then));
        return;
    }
    std::string failure = log;
    failure.append(problem->message);
    client.call<Rendavia::failTask>({lease.taskId, std::move(failure)}, std::move(then));
}

void RenderTask::report(Result<void> result) {
    if (!result && waitsForServer(result.error())) {
        reported = false;
        waitForServer();
        return;
    }
    if (!result)
        std::fprintf(stderr, "Task %lld was not reported: %s\n", static_cast<long long>(lease.taskId), result.error().message.c_str());
    ended();
}

}
