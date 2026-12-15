#include "Server/Blobs/JobService.h"

#include <algorithm>
#include <format>
#include <ranges>
#include <unordered_set>
#include <utility>

#include "Server/Blobs/BlobStore.h"
#include "Server/Blobs/Sql.h"
#include "Server/Inspect/Report.h"

namespace Rendavia::Server {

namespace {

using RmlKit::Core::fail;

constexpr auto integer = [](auto value) {
    return static_cast<std::int64_t>(std::to_underlying(value));
};

bool isProjectPath(const std::string_view path) {
    if (path.empty() || path.find_first_of("\\:") != std::string_view::npos)
        return false;
    return std::ranges::all_of(std::views::split(path, '/'), [](const auto part) {
        const std::string_view name(part.begin(), part.end());
        return !name.empty() && name != "." && name != "..";
    });
}

Result<void> checkFiles(const std::vector<FileEntry>& files, const std::string_view blendPath) {
    if (files.empty())
        return fail("bad-request", "A job needs at least one file.");
    std::unordered_set<std::string_view> paths;
    paths.reserve(files.size());
    for (const FileEntry& file : files) {
        if (!isProjectPath(file.path))
            return fail("bad-path", "The path " + file.path + " is not a relative path inside the project.");
        if (!isBlobHash(file.hash))
            return fail("bad-hash", "A blob hash is 64 lowercase hex digits.");
        if (!paths.insert(file.path).second)
            return fail("bad-path", "The path " + file.path + " is in the job twice.");
    }
    if (!blendPath.ends_with(".blend") || !paths.contains(blendPath))
        return fail("bad-path", "The blend file must be one of the files of the job.");
    return {};
}

bool cancellable(const JobStatus status) {
    return status == JobStatus::Inspecting || status == JobStatus::NeedsFix || status == JobStatus::Waiting || status == JobStatus::Rendering;
}

bool resubmittable(const JobStatus status) {
    return status == JobStatus::NeedsFix || status == JobStatus::Failed || status == JobStatus::Cancelled || status == JobStatus::Done;
}

}

JobService::JobService(Database& database, Scheduler& scheduler, std::function<std::int64_t()> clock)
    : database(database), scheduler(scheduler), clock(std::move(clock)) {}

void JobService::onFilesChanged(std::function<void(std::int64_t job)> action) {
    filesChanged = std::move(action);
}

void JobService::onInspecting(std::function<void(std::int64_t job)> action) {
    inspecting = std::move(action);
}

void JobService::serve(RmlKit::Rpc::Server& server) {
    server.on<Rendavia::createJob>([this](const PersonCaller& caller, std::string name, std::vector<FileEntry> files, std::string blendPath,
                                          Renderers renderers, std::vector<std::string> chosenUsers) {
        return createJob(caller, name, files, blendPath, renderers, chosenUsers);
    });
    server.on<Rendavia::myJobs>([this](const PersonCaller& caller) {
        return myJobs(caller);
    });
    server.on<Rendavia::allJobs>([this](const AdminCaller& caller) {
        return allJobs(caller);
    });
    server.on<Rendavia::job>([this](const PersonCaller& caller, std::int64_t id) {
        return job(caller, id);
    });
    server.on<Rendavia::cancelJob>([this](const PersonCaller& caller, std::int64_t id) {
        return cancelJob(caller, id);
    });
    server.on<Rendavia::resubmitJob>([this](const PersonCaller& caller, std::int64_t id) {
        return resubmitJob(caller, id);
    });
    server.on<Rendavia::renderAnyway>([this](const PersonCaller& caller, std::int64_t id) {
        return renderAnyway(caller, id);
    });
    server.on<Rendavia::addJobFiles>([this](const PersonCaller& caller, std::int64_t id, std::vector<FileEntry> files) {
        return addJobFiles(caller, id, files);
    });
    server.on<Rendavia::userNames>([this](const PersonCaller& caller) {
        return userNames(caller);
    });
}

Result<std::int64_t> JobService::createJob(const PersonCaller& caller, const std::string_view name, const std::vector<FileEntry>& files,
                                           const std::string_view blendPath, const Renderers renderers, const std::vector<std::string>& chosenUsers) {
    if (name.empty() || name.size() > maxNameLength)
        return fail("bad-request", "A job name has 1 to 200 characters.");
    if (std::to_underlying(renderers) > std::to_underlying(Renderers::Chosen))
        return fail("bad-request", "The renderers of the job are not valid.");
    if (renderers != Renderers::Chosen && !chosenUsers.empty())
        return fail("bad-request", "Only a job for chosen renderers names users.");
    if (auto checked = checkFiles(files, blendPath); !checked)
        return std::unexpected(checked.error());
    Sql::Transaction transaction(database);
    if (auto begun = transaction.begin(); !begun)
        return std::unexpected(begun.error());
    if (auto inserted = insertJob(caller, name, blendPath, renderers); !inserted)
        return std::unexpected(inserted.error());
    const std::int64_t id = database.lastInsertId();
    for (const FileEntry& file : files)
        if (auto added = insertFile(id, file); !added)
            return std::unexpected(added.error());
    for (const std::string& user : chosenUsers) {
        const auto known = Sql::exists(database, "SELECT 1 FROM users WHERE name = ? AND disabled = 0", std::string_view(user));
        if (!known)
            return std::unexpected(known.error());
        if (!*known)
            return fail("unknown-user", "The server has no user " + user + ".");
        if (auto chosen = Sql::run(database, "INSERT OR IGNORE INTO job_chosen (job, user) VALUES (?, ?)", id, std::string_view(user)); !chosen)
            return std::unexpected(chosen.error());
    }
    if (auto counted = Sql::run(database, "UPDATE blobs SET refs = refs + 1 WHERE hash IN (SELECT DISTINCT hash FROM job_files WHERE job = ?)", id); !counted)
        return std::unexpected(counted.error());
    if (auto committed = transaction.commit(); !committed)
        return std::unexpected(committed.error());
    if (filesChanged)
        filesChanged(id);
    if (inspecting)
        inspecting(id);
    scheduler.announceJob(id);
    return id;
}

Result<void> JobService::insertJob(const PersonCaller& caller, const std::string_view name, const std::string_view blendPath, const Renderers renderers) {
    return Sql::run(database, "INSERT INTO jobs (owner, name, status, blend_path, renderers, report, created) VALUES (?, ?, ?, ?, ?, NULL, ?)",
                    std::string_view(caller.user), name, integer(JobStatus::Inspecting), blendPath, integer(renderers), clock());
}

Result<void> JobService::insertFile(const std::int64_t job, const FileEntry& file) {
    auto blob = Sql::query(database, "SELECT size FROM blobs WHERE hash = ?", std::string_view(file.hash));
    if (!blob)
        return std::unexpected(blob.error());
    const auto found = blob->step();
    if (!found)
        return std::unexpected(found.error());
    if (!*found)
        return fail("missing-blob", "The server has no blob for " + file.path + ". Upload it first.");
    if (blob->integer(0) != file.size)
        return fail("bad-size", "The size of " + file.path + " does not match its blob.");
    return Sql::run(database, "INSERT INTO job_files (job, path, hash, executable) VALUES (?, ?, ?, ?)", job, std::string_view(file.path),
                    std::string_view(file.hash), file.executable ? 1 : 0);
}

Result<std::vector<JobSummary>> JobService::summaries(Statement& ids) {
    std::vector<std::int64_t> found;
    while (true) {
        const auto row = ids.step();
        if (!row)
            return std::unexpected(row.error());
        if (!*row)
            break;
        found.push_back(ids.integer(0));
    }
    std::vector<JobSummary> result;
    result.reserve(found.size());
    for (const std::int64_t id : found) {
        auto summary = scheduler.summary(id);
        if (!summary)
            return std::unexpected(summary.error());
        result.push_back(std::move(*summary));
    }
    return result;
}

Result<std::vector<JobSummary>> JobService::myJobs(const PersonCaller& caller) {
    auto ids = Sql::query(database, "SELECT id FROM jobs WHERE owner = ? ORDER BY id DESC", std::string_view(caller.user));
    if (!ids)
        return std::unexpected(ids.error());
    return summaries(*ids);
}

Result<std::vector<JobSummary>> JobService::allJobs(const AdminCaller&) {
    auto ids = Sql::query(database, "SELECT id FROM jobs ORDER BY id DESC");
    if (!ids)
        return std::unexpected(ids.error());
    return summaries(*ids);
}

Result<JobService::Owned> JobService::visibleJob(const PersonCaller& caller, const std::int64_t id) {
    auto row = Sql::query(database, "SELECT owner, status FROM jobs WHERE id = ?", id);
    if (!row)
        return std::unexpected(row.error());
    const auto found = row->step();
    if (!found)
        return std::unexpected(found.error());
    if (!*found || (row->text(0) != caller.user && caller.role != Role::Admin))
        return fail("not-found", "The server has no such job.");
    return Owned{.owner = std::string(row->text(0)), .status = static_cast<JobStatus>(row->integer(1))};
}

Result<JobDetail> JobService::job(const PersonCaller& caller, const std::int64_t id) {
    if (auto visible = visibleJob(caller, id); !visible)
        return std::unexpected(visible.error());
    auto summary = scheduler.summary(id);
    if (!summary)
        return std::unexpected(summary.error());
    JobDetail detail{.summary = std::move(*summary)};
    auto row = Sql::query(database, "SELECT renderers, report FROM jobs WHERE id = ?", id);
    if (!row)
        return std::unexpected(row.error());
    if (auto stepped = row->step(); !stepped)
        return std::unexpected(stepped.error());
    detail.renderers = static_cast<Renderers>(row->integer(0));
    if (!row->isNull(1)) {
        auto report = readReport(row->text(1));
        if (!report)
            return std::unexpected(report.error());
        detail.report = std::move(*report);
    }
    const auto readColumn = [&](const std::string_view sql, std::vector<std::string>& values) -> Result<void> {
        auto rows = Sql::query(database, sql, id);
        if (!rows)
            return std::unexpected(rows.error());
        while (true) {
            const auto next = rows->step();
            if (!next)
                return std::unexpected(next.error());
            if (!*next)
                return {};
            values.emplace_back(rows->text(0));
        }
    };
    if (auto chosen = readColumn("SELECT user FROM job_chosen WHERE job = ? ORDER BY user", detail.chosenUsers); !chosen)
        return std::unexpected(chosen.error());
    if (auto outputs = readColumn("SELECT path FROM outputs WHERE job = ? ORDER BY path", detail.outputs); !outputs)
        return std::unexpected(outputs.error());
    auto log = taskLog(id);
    if (!log)
        return std::unexpected(log.error());
    detail.log = std::move(*log);
    return detail;
}

Result<std::string> JobService::taskLog(const std::int64_t id) {
    auto rows = Sql::query(database, "SELECT frame_start, frame_end, log FROM tasks WHERE job = ? AND log IS NOT NULL AND log != '' ORDER BY frame_start", id);
    if (!rows)
        return std::unexpected(rows.error());
    auto inspection = Sql::query(database, "SELECT inspection_log FROM jobs WHERE id = ? AND inspection_log IS NOT NULL AND inspection_log != ''", id);
    if (!inspection)
        return std::unexpected(inspection.error());
    const auto failed = inspection->step();
    if (!failed)
        return std::unexpected(failed.error());
    std::string log = *failed ? "Inspection:\n" + std::string(inspection->text(0)) + '\n' : std::string();
    while (true) {
        const auto next = rows->step();
        if (!next)
            return std::unexpected(next.error());
        if (!*next)
            return log;
        log += "Frames " + std::to_string(rows->integer(0)) + "-" + std::to_string(rows->integer(1)) + ":\n";
        log += rows->text(2);
        log += '\n';
    }
}

Result<void> JobService::cancelJob(const PersonCaller& caller, const std::int64_t id) {
    const auto visible = visibleJob(caller, id);
    if (!visible)
        return std::unexpected(visible.error());
    if (!cancellable(visible->status))
        return fail("bad-state", "The job has ended and cannot be cancelled.");
    Sql::Transaction transaction(database);
    if (auto begun = transaction.begin(); !begun)
        return begun;
    if (auto stopped = Sql::run(database, "UPDATE jobs SET status = ?, finished = ? WHERE id = ?", integer(JobStatus::Cancelled), clock(), id); !stopped)
        return stopped;
    if (auto tasks = Sql::run(database, "UPDATE tasks SET status = ?, lease_until = NULL WHERE job = ? AND status IN (?, ?)", integer(TaskStatus::Failed), id,
                              integer(TaskStatus::Queued), integer(TaskStatus::Leased));
        !tasks)
        return tasks;
    if (auto committed = transaction.commit(); !committed)
        return committed;
    announce(id);
    return {};
}

Result<void> JobService::resubmitJob(const PersonCaller& caller, const std::int64_t id) {
    const auto visible = visibleJob(caller, id);
    if (!visible)
        return std::unexpected(visible.error());
    if (!resubmittable(visible->status))
        return fail("bad-state", "Only a job that has ended can be rendered again.");
    if (visible->status == JobStatus::Failed || visible->status == JobStatus::Cancelled) {
        const auto retried = retryTasks(id);
        if (!retried)
            return std::unexpected(retried.error());
        if (*retried)
            return {};
    }
    //! A job without frame tasks, or a done job, starts again at the inspection, and the nodes that accepted it keep their accept.
    Sql::Transaction transaction(database);
    if (auto begun = transaction.begin(); !begun)
        return begun;
    for (const std::string_view table : {"tasks", "outputs", "job_declines"})
        if (auto cleared = Sql::run(database, "DELETE FROM " + std::string(table) + " WHERE job = ?", id); !cleared)
            return cleared;
    if (auto reset = Sql::run(database, "UPDATE jobs SET status = ?, report = NULL, inspection_log = NULL, finished = NULL WHERE id = ?",
                              integer(JobStatus::Inspecting), id);
        !reset)
        return reset;
    if (auto committed = transaction.commit(); !committed)
        return committed;
    if (inspecting)
        inspecting(id);
    announce(id);
    return {};
}

Result<void> JobService::renderAnyway(const PersonCaller& caller, const std::int64_t id) {
    const auto visible = visibleJob(caller, id);
    if (!visible)
        return std::unexpected(visible.error());
    if (visible->status != JobStatus::NeedsFix)
        return fail("bad-state", "Only a job that needs a fix renders without its missing files.");
    if (auto waiting =
            Sql::run(database, "UPDATE jobs SET status = ? WHERE id = ? AND status = ?", integer(JobStatus::Waiting), id, integer(JobStatus::NeedsFix));
        !waiting)
        return waiting;
    announce(id);
    return {};
}

Result<void> JobService::addJobFiles(const PersonCaller& caller, const std::int64_t id, const std::vector<FileEntry>& files) {
    const auto visible = visibleJob(caller, id);
    if (!visible)
        return std::unexpected(visible.error());
    if (visible->status != JobStatus::NeedsFix)
        return fail("bad-state", "Files are added only to a job that needs a fix.");
    if (files.empty() || files.size() > maxAddedFiles)
        return fail("bad-request", std::format("Add 1 to {} files at a time.", maxAddedFiles));
    std::unordered_set<std::string_view> paths;
    std::vector<const FileEntry*> added;
    for (const FileEntry& file : files) {
        if (!isProjectPath(file.path))
            return fail("bad-path", "The path " + file.path + " is not a relative path inside the project.");
        if (!isBlobHash(file.hash))
            return fail("bad-hash", "A blob hash is 64 lowercase hex digits.");
        if (!paths.insert(file.path).second)
            return fail("bad-path", "The path " + file.path + " is in the list twice.");
        const auto same = Sql::exists(database, "SELECT 1 FROM job_files WHERE job = ? AND path = ? AND hash = ?", id, std::string_view(file.path),
                                      std::string_view(file.hash));
        if (!same)
            return std::unexpected(same.error());
        //! A frame of a sequence that the job already has comes again with the frames beside it, and the job keeps it.
        if (*same)
            continue;
        const auto taken = Sql::exists(database, "SELECT 1 FROM job_files WHERE job = ? AND path = ?", id, std::string_view(file.path));
        if (!taken)
            return std::unexpected(taken.error());
        if (*taken)
            return fail("bad-path", "The job already has another file at " + file.path + ".");
        added.push_back(&file);
    }
    Sql::Transaction transaction(database);
    if (auto begun = transaction.begin(); !begun)
        return begun;
    for (const FileEntry* file : added) {
        if (auto counted =
                Sql::run(database, "UPDATE blobs SET refs = refs + 1 WHERE hash = ?1 AND NOT EXISTS (SELECT 1 FROM job_files WHERE job = ?2 AND hash = ?1)",
                         std::string_view(file->hash), id);
            !counted)
            return counted;
        if (auto inserted = insertFile(id, *file); !inserted)
            return inserted;
    }
    if (auto reset = Sql::run(database, "UPDATE jobs SET status = ?, report = NULL, inspection_log = NULL WHERE id = ?", integer(JobStatus::Inspecting), id);
        !reset)
        return reset;
    if (auto committed = transaction.commit(); !committed)
        return committed;
    if (filesChanged)
        filesChanged(id);
    if (inspecting)
        inspecting(id);
    announce(id);
    return {};
}

//! A retry queues the failed frames again and keeps the done frames; when all frames are done, only the zip is made again.
Result<bool> JobService::retryTasks(const std::int64_t id) {
    auto counted = Sql::query(database, "SELECT COUNT(*), COALESCE(SUM(status != ?), 0) FROM tasks WHERE job = ?", integer(TaskStatus::Done), id);
    if (!counted)
        return std::unexpected(counted.error());
    if (auto row = counted->step(); !row)
        return std::unexpected(row.error());
    if (counted->integer(0) == 0)
        return false;
    const bool open = counted->integer(1) != 0;
    Sql::Transaction transaction(database);
    if (auto begun = transaction.begin(); !begun)
        return std::unexpected(begun.error());
    if (auto queued = Sql::run(database, "UPDATE tasks SET status = ?, node = NULL, lease_until = NULL, attempts = 0, log = NULL WHERE job = ? AND status = ?",
                               integer(TaskStatus::Queued), id, integer(TaskStatus::Failed));
        !queued)
        return std::unexpected(queued.error());
    if (auto reset = Sql::run(database, "UPDATE jobs SET status = ?, finished = NULL WHERE id = ?", integer(JobStatus::Waiting), id); !reset)
        return std::unexpected(reset.error());
    if (auto committed = transaction.commit(); !committed)
        return std::unexpected(committed.error());
    if (!open) {
        if (auto packed = scheduler.pack(id); !packed)
            return std::unexpected(packed.error());
        return true;
    }
    announce(id);
    return true;
}

Result<std::vector<std::string>> JobService::userNames(const PersonCaller&) {
    auto rows = Sql::query(database, "SELECT name FROM users WHERE disabled = 0 ORDER BY name");
    if (!rows)
        return std::unexpected(rows.error());
    std::vector<std::string> names;
    while (true) {
        const auto next = rows->step();
        if (!next)
            return std::unexpected(next.error());
        if (!*next)
            return names;
        names.emplace_back(rows->text(0));
    }
}

void JobService::announce(const std::int64_t id) {
    scheduler.announceJob(id);
    scheduler.announceOffers();
}

}
