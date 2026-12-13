#include "Hub/Inspect/Inspector.h"

#include <cstdio>
#include <format>
#include <utility>
#include <vector>

#include "RmlKit/Core/Utf8Path.h"
#include "Shared/ApiJson.h"

namespace Rendavia::Hub {

namespace {

using RmlKit::Core::fail;

constexpr std::string_view reportMarker = "RENDAVIA_REPORT ";
constexpr std::uint32_t inspectMemoryMegabytes = 8192;
constexpr std::size_t logTailBytes = 4000;

std::filesystem::path projectPath(const std::filesystem::path& project, std::string_view relative) {
    const std::filesystem::path path = RmlKit::Core::pathFromUtf8(std::string(relative).c_str());
    if (relative.empty() || path.has_root_name() || path.has_root_directory())
        return {};
    const std::filesystem::path normal = path.lexically_normal();
    if (normal.empty() || *normal.begin() == "..")
        return {};
    return project / normal;
}

class FolderRemover final {
public:
    explicit FolderRemover(std::filesystem::path folder) : folder(std::move(folder)) {}
    ~FolderRemover() {
        std::error_code ignored;
        std::filesystem::remove_all(folder, ignored);
    }

    FolderRemover(const FolderRemover&) = delete;
    FolderRemover& operator=(const FolderRemover&) = delete;

private:
    std::filesystem::path folder;
};

}

std::expected<InspectReport, RmlKit::Core::Error> readReport(std::string_view json) {
    InspectReport report;
    if (const auto error = glz::read_json(report, json))
        return fail("inspect-report", "The inspection report is not valid: " + glz::format_error(error, json));
    return report;
}

Inspector::Inspector(std::filesystem::path databasePath, std::filesystem::path dataFolder, JobChanged jobChanged)
    : databasePath(std::move(databasePath)), dataFolder(std::move(dataFolder)), jobChanged(std::move(jobChanged)) {}

Inspector::~Inspector() {
    thread.request_stop();
    const std::scoped_lock lock(mutex);
    if (runner)
        runner->cancel();
}

std::expected<void, RmlKit::Core::Error> Inspector::start() {
    if (auto opened = database.open(RmlKit::Core::utf8(databasePath)); !opened)
        return opened;
    if (auto queuedJobs = queueUnfinishedJobs(); !queuedJobs)
        return queuedJobs;
    thread = std::jthread([this](const std::stop_token& stop) {
        work(stop);
    });
    return {};
}

void Inspector::inspect(std::int64_t jobId) {
    {
        const std::scoped_lock lock(mutex);
        queue.push_back(jobId);
    }
    queued.notify_one();
}

std::expected<void, RmlKit::Core::Error> Inspector::queueUnfinishedJobs() {
    auto statement = database.prepare("SELECT id FROM jobs WHERE status = ? ORDER BY id");
    if (!statement)
        return std::unexpected(statement.error());
    if (auto bound = statement->bind(std::to_underlying(JobStatus::Inspecting)); !bound)
        return bound;
    for (auto row = statement->step(); row.value_or(false); row = statement->step())
        queue.push_back(statement->integer(0));
    return {};
}

void Inspector::work(const std::stop_token& stop) {
    while (true) {
        std::int64_t jobId = 0;
        {
            std::unique_lock lock(mutex);
            if (!queued.wait(lock, stop, [this] {
                    return !queue.empty();
                }))
                return;
            jobId = queue.front();
            queue.pop_front();
        }
        inspectNow(jobId, stop);
    }
}

void Inspector::inspectNow(std::int64_t jobId, const std::stop_token& stop) {
    const auto job = readJob(jobId);
    if (!job) {
        std::fprintf(stderr, "Inspection of job %lld does not start: %s\n", static_cast<long long>(jobId), job.error().message.c_str());
        return;
    }
    const std::filesystem::path project = dataFolder / "inspect" / std::to_string(jobId);
    const FolderRemover remover(project);
    auto report = materialize(jobId, project).and_then([&] {
        return runInspection(jobId, project, *job, stop);
    });
    if (!report && report.error().isCancelled())
        return;
    if (!report) {
        std::fprintf(stderr, "Inspection of job %lld failed: %s\n", static_cast<long long>(jobId), report.error().message.c_str());
        finish(jobId, JobStatus::Failed, {});
        return;
    }
    const auto parsed = readReport(*report);
    if (!parsed) {
        std::fprintf(stderr, "Inspection of job %lld failed: %s\n", static_cast<long long>(jobId), parsed.error().message.c_str());
        finish(jobId, JobStatus::Failed, {});
        return;
    }
    finish(jobId, parsed->missing.empty() ? JobStatus::Waiting : JobStatus::NeedsFix, *report);
}

std::expected<Inspector::Job, RmlKit::Core::Error> Inspector::readJob(std::int64_t jobId) {
    auto statement = database.prepare("SELECT blend_path, image_digest FROM jobs WHERE id = ? AND status = ?");
    if (!statement)
        return std::unexpected(statement.error());
    if (auto bound = statement->bind(jobId, std::to_underlying(JobStatus::Inspecting)); !bound)
        return std::unexpected(bound.error());
    const auto row = statement->step();
    if (!row)
        return std::unexpected(row.error());
    if (!*row)
        return fail("inspect-job", "The job does not exist or is not waiting for inspection.");
    return Job{std::string(statement->text(0)), std::string(statement->text(1))};
}

std::expected<void, RmlKit::Core::Error> Inspector::materialize(std::int64_t jobId, const std::filesystem::path& project) {
    std::error_code error;
    std::filesystem::remove_all(project, error);
    if (std::filesystem::create_directories(project, error); error)
        return fail("inspect-folder", std::format("{}: {}", RmlKit::Core::utf8(project), error.message()));
    auto statement = database.prepare("SELECT path, hash FROM job_files WHERE job = ?");
    if (!statement)
        return std::unexpected(statement.error());
    if (auto bound = statement->bind(jobId); !bound)
        return bound;
    const std::filesystem::path blobs = dataFolder / "blobs";
    while (true) {
        const auto row = statement->step();
        if (!row)
            return std::unexpected(row.error());
        if (!*row)
            return {};
        const std::string_view path = statement->text(0);
        const std::string_view hash = statement->text(1);
        const std::filesystem::path target = projectPath(project, path);
        if (target.empty() || hash.size() < 2)
            return fail("inspect-file", std::format("The job file '{}' has an invalid path or hash.", path));
        const std::filesystem::path blob = blobs / hash.substr(0, 2) / hash;
        if (std::filesystem::create_directories(target.parent_path(), error); error)
            return fail("inspect-folder", std::format("{}: {}", path, error.message()));
        if (std::filesystem::create_hard_link(blob, target, error); error)
            return fail("inspect-file", std::format("{} ({}): {}", path, hash, error.message()));
    }
}

std::expected<std::string, RmlKit::Core::Error> Inspector::runInspection(std::int64_t jobId, const std::filesystem::path& project, const Job& job,
                                                                         const std::stop_token& stop) {
    Shared::PodmanRunner podman("rendavia-inspect-" + std::to_string(jobId));
    {
        const std::scoped_lock lock(mutex);
        if (stop.stop_requested())
            return RmlKit::Core::cancelled();
        runner = &podman;
    }
    const auto arguments = Shared::inspectArguments(
        podman.name(), {.image = job.image, .workspace = project, .memoryMegabytes = inspectMemoryMegabytes, .blendPath = job.blendPath});
    std::string report;
    std::string log;
    const auto status = podman.run(arguments, [&](Shared::OutputStream, std::string_view line) {
        if (line.starts_with(reportMarker)) {
            report = line.substr(reportMarker.size());
            return;
        }
        log.append(line).push_back('\n');
        if (log.size() > 2 * logTailBytes)
            log.erase(0, log.size() - logTailBytes);
    });
    {
        const std::scoped_lock lock(mutex);
        runner = nullptr;
    }
    if (!status)
        return std::unexpected(status.error());
    if (*status != 0 || report.empty())
        return fail("inspect-run", std::format("The inspection exited with code {} and no report:\n{}", *status, log));
    return report;
}

void Inspector::finish(std::int64_t jobId, JobStatus status, std::string_view report) {
    const std::optional<std::string_view> storedReport = report.empty() ? std::nullopt : std::optional(report);
    auto updated = database.prepare("UPDATE jobs SET status = ?, report = ? WHERE id = ? AND status = ?").and_then([&](Statement statement) {
        return statement.bind(std::to_underlying(status), storedReport, jobId, std::to_underlying(JobStatus::Inspecting)).and_then([&] {
            return statement.run();
        });
    });
    if (!updated) {
        std::fprintf(stderr, "Inspection of job %lld is not saved: %s\n", static_cast<long long>(jobId), updated.error().message.c_str());
        return;
    }
    if (database.changes() > 0)
        jobChanged(jobId);
}

}
