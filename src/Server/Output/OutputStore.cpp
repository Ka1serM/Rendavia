#include "Server/Output/OutputStore.h"

#include <algorithm>
#include <charconv>
#include <cstdio>
#include <fstream>
#include <memory>
#include <optional>
#include <utility>
#include <vector>

#include <monocypher.h>
#include <zip.h>

#include "RmlKit/Core/Utf8Path.h"
#include "Server/Scheduler/Scheduler.h"

namespace Rendavia::Server {

namespace {

using RmlKit::Core::fail;

constexpr std::size_t macSize = 32;
constexpr std::string_view base64Alphabet = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_";

constexpr auto integer = [](auto value) {
    return static_cast<std::int64_t>(std::to_underlying(value));
};

template <typename... Values>
Result<Statement> query(Database& database, const std::string_view sql, const Values&... values) {
    auto statement = database.prepare(sql);
    if (!statement)
        return std::unexpected(statement.error());
    if (auto bound = statement->bind(values...); !bound)
        return std::unexpected(bound.error());
    return statement;
}

template <typename... Values>
Result<void> run(Database& database, const std::string_view sql, const Values&... values) {
    return query(database, sql, values...).and_then([](Statement statement) {
        return statement.run();
    });
}

template <typename... Values>
Result<bool> exists(Database& database, const std::string_view sql, const Values&... values) {
    auto statement = query(database, sql, values...);
    if (!statement)
        return std::unexpected(statement.error());
    return statement->step();
}

std::optional<std::int64_t> parseInteger(const std::string_view text) {
    std::int64_t value = 0;
    const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), value);
    if (text.empty() || error != std::errc{} || end != text.data() + text.size())
        return std::nullopt;
    return value;
}

bool isRelativePath(const std::string_view path) {
    if (path.empty() || path.find_first_of(std::string_view("\\:\0", 3)) != std::string_view::npos)
        return false;
    std::size_t start = 0;
    while (start <= path.size()) {
        const std::size_t end = std::min(path.find('/', start), path.size());
        const std::string_view part = path.substr(start, end - start);
        if (part.empty() || part == "." || part == "..")
            return false;
        start = end + 1;
    }
    return true;
}

std::filesystem::path relativePath(const std::string_view path) {
    return std::filesystem::path(std::u8string_view(reinterpret_cast<const char8_t*>(path.data()), path.size()));
}

std::string encodeBase64(const std::string_view bytes) {
    std::string text;
    text.reserve((bytes.size() * 4 + 2) / 3);
    std::uint32_t bits = 0;
    int count = 0;
    for (const char byte : bytes) {
        bits = (bits << 8) | static_cast<std::uint8_t>(byte);
        count += 8;
        for (; count >= 6; count -= 6)
            text += base64Alphabet[(bits >> (count - 6)) & 63];
    }
    if (count > 0)
        text += base64Alphabet[(bits << (6 - count)) & 63];
    return text;
}

std::optional<std::string> decodeBase64(const std::string_view text) {
    std::string bytes;
    bytes.reserve(text.size() * 3 / 4);
    std::uint32_t bits = 0;
    int count = 0;
    for (const char character : text) {
        const std::size_t value = base64Alphabet.find(character);
        if (value == std::string_view::npos)
            return std::nullopt;
        bits = (bits << 6) | static_cast<std::uint32_t>(value);
        count += 6;
        if (count < 8)
            continue;
        count -= 8;
        bytes += static_cast<char>((bits >> count) & 255);
    }
    if (count >= 6 || (bits & ((1u << count) - 1)) != 0)
        return std::nullopt;
    return bytes;
}

struct ZipDiscard {
    void operator()(zip_t* archive) const { zip_discard(archive); }
};

//! An output path never starts with a slash, so this file name of a link means the uploaded files of the job.
constexpr std::string_view sourceFile = "/sources";

Result<void> zipFailure(zip_t* archive) {
    return fail("zip", zip_strerror(archive));
}

}

OutputStore::OutputStore(RmlKit::Rpc::Server& server, Scheduler& scheduler, std::filesystem::path dataFolder, std::string origin,
                         std::function<std::int64_t()> clock)
    : server(server), scheduler(scheduler), dataFolder(std::move(dataFolder)), origin(std::move(origin)), clock(std::move(clock)) {}

OutputStore::~OutputStore() = default;

Result<void> OutputStore::open(const std::string& databasePath, const std::filesystem::path& keyFile) {
    clockStart = clock();
    std::ifstream file(keyFile, std::ios::binary);
    const std::string text((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
    if (!file.is_open() || text.size() < 32 || text.size() > key.size())
        return fail("download-key", "The download key file " + RmlKit::Core::utf8(keyFile) + " must hold 32 to 64 bytes.");
    std::copy(text.begin(), text.end(), key.begin());
    keySize = text.size();
    return database.open(databasePath);
}

Result<void> OutputStore::serve() {
    server.on<Rendavia::downloadLink>([this](const PersonCaller& caller, const std::int64_t id, const std::string& file) {
        return downloadLink(caller, id, file);
    });
    server.onDownload("/files/", [this](const std::string_view token) {
        return download(token);
    });
    scheduler.onPacking([this](const std::int64_t jobId) {
        pack(jobId);
    });
    std::vector<std::int64_t> unlinked;
    {
        const std::scoped_lock lock(databaseMutex);
        auto jobs = query(database, "SELECT id FROM jobs");
        if (!jobs)
            return std::unexpected(jobs.error());
        while (true) {
            const auto row = jobs->step();
            if (!row)
                return std::unexpected(row.error());
            if (!*row)
                break;
            std::error_code error;
            if (!std::filesystem::is_directory(dataFolder / "files" / std::to_string(jobs->integer(0)), error))
                unlinked.push_back(jobs->integer(0));
        }
    }
    for (const std::int64_t jobId : unlinked)
        if (auto linked = linkFiles(jobId); !linked)
            std::fprintf(stderr, "Files: %s\n", linked.error().message.c_str());
    std::vector<std::int64_t> packing;
    {
        const std::scoped_lock lock(databaseMutex);
        auto jobs = query(database, "SELECT id FROM jobs WHERE status = ?", integer(JobStatus::Packing));
        if (!jobs)
            return std::unexpected(jobs.error());
        while (true) {
            const auto row = jobs->step();
            if (!row)
                return std::unexpected(row.error());
            if (!*row)
                break;
            packing.push_back(jobs->integer(0));
        }
    }
    thread = std::jthread([this](const std::stop_token& stop) {
        work(stop);
    });
    for (const std::int64_t jobId : packing)
        pack(jobId);
    return {};
}

Result<OutputStore::OutputKey> OutputStore::leasedOutput(const std::int64_t nodeId, const std::string_view key) {
    constexpr std::string_view prefix = "job/";
    if (!key.starts_with(prefix))
        return fail("bad-key", "An output key starts with job/.");
    const std::string_view rest = key.substr(prefix.size());
    const std::size_t slash = rest.find('/');
    const auto job = parseInteger(rest.substr(0, slash));
    if (slash == std::string_view::npos || !job || !isRelativePath(rest.substr(slash + 1)))
        return fail("bad-key", "An output key is job/<job id>/<relative path>.");
    const std::scoped_lock lock(databaseMutex);
    auto leased =
        query(database, "SELECT id FROM tasks WHERE job = ? AND node = ? AND status = ? AND (lease_until IS NULL OR lease_until >= ?) ORDER BY id LIMIT 1",
              *job, nodeId, integer(TaskStatus::Leased), clock());
    if (!leased)
        return std::unexpected(leased.error());
    const auto found = leased->step();
    if (!found)
        return std::unexpected(found.error());
    if (!*found)
        return fail("forbidden", "The node holds no lease on this job.");
    const std::int64_t task = leased->integer(0);
    return OutputKey{.job = *job, .path = std::string(rest.substr(slash + 1)), .lease = std::format("{}-{}-{}", clockStart, task, scheduler.leaseNumber(task))};
}

Result<std::filesystem::path> OutputStore::uploadTarget(const std::int64_t nodeId, const std::string_view key, const std::int64_t size) {
    if (size < 0)
        return fail("bad-request", "The size of an output is negative.");
    const auto output = leasedOutput(nodeId, key);
    if (!output)
        return std::unexpected(output.error());
    //! Each attempt of a task has its own partial files, so an upload never continues the file of an older attempt.
    std::filesystem::path target = dataFolder / "output-parts" / std::to_string(output->job) / output->lease / relativePath(output->path);
    std::error_code error;
    std::filesystem::create_directories(target.parent_path(), error);
    if (error)
        return fail("io", "The output folder cannot be made: " + error.message());
    return target;
}

Result<void> OutputStore::commit(const std::int64_t nodeId, const std::string_view key, const std::filesystem::path& tempFile) {
    const auto output = leasedOutput(nodeId, key);
    if (!output)
        return std::unexpected(output.error());
    const std::filesystem::path target = dataFolder / "outputs" / std::to_string(output->job) / relativePath(output->path);
    std::error_code error;
    const std::uintmax_t size = std::filesystem::file_size(tempFile, error);
    if (!error)
        std::filesystem::create_directories(target.parent_path(), error);
    if (!error)
        std::filesystem::rename(tempFile, target, error);
    if (error)
        return fail("io", "The output cannot be stored: " + error.message());
    {
        const std::scoped_lock lock(databaseMutex);
        if (auto stored =
                run(database, "INSERT OR REPLACE INTO outputs (job, path, size) VALUES (?, ?, ?)", output->job, output->path, static_cast<std::int64_t>(size));
            !stored)
            return stored;
    }
    server.post([this, job = output->job] {
        scheduler.announceJob(job);
    });
    return {};
}

std::string OutputStore::sign(const std::string_view payload) const {
    std::array<std::uint8_t, macSize> mac{};
    crypto_blake2b_keyed(mac.data(), mac.size(), key.data(), keySize, reinterpret_cast<const std::uint8_t*>(payload.data()), payload.size());
    return std::string(reinterpret_cast<const char*>(mac.data()), mac.size());
}

Result<std::string> OutputStore::downloadLink(const PersonCaller& caller, const std::int64_t jobId, const std::string_view file) {
    const std::scoped_lock lock(databaseMutex);
    auto job = query(database, "SELECT owner, status FROM jobs WHERE id = ?", jobId);
    if (!job)
        return std::unexpected(job.error());
    const auto found = job->step();
    if (!found)
        return std::unexpected(found.error());
    if (!*found)
        return fail("not-found", "There is no such job.");
    if (caller.role != Role::Admin && job->text(0) != caller.user) {
        //! The owner of a node that accepted or rendered a job gets its uploaded files, to find out why a render fails.
        const auto helper =
            file == sourceFile ? exists(database,
                                        "SELECT 1 FROM nodes n WHERE n.owner = ?1 AND (EXISTS (SELECT 1 FROM job_accepts a WHERE a.job = ?2 AND a.node = n.id) "
                                        "OR EXISTS (SELECT 1 FROM tasks t WHERE t.job = ?2 AND t.node = n.id))",
                                        std::string_view(caller.user), jobId)
                               : Result<bool>(false);
        if (!helper)
            return std::unexpected(helper.error());
        if (!*helper)
            return fail("not-found", "There is no such job.");
    }
    if (file.empty() && job->integer(1) != integer(JobStatus::Done))
        return fail("not-ready", "The zip of this job is not ready.");
    if (!file.empty() && file != sourceFile) {
        const auto output = exists(database, "SELECT 1 FROM outputs WHERE job = ? AND path = ?", jobId, file);
        if (!output)
            return std::unexpected(output.error());
        if (!*output)
            return fail("not-found", "The job has no such output.");
    }
    const std::string payload = std::to_string(jobId) + "|" + std::string(file) + "|" + std::to_string(clock() + linkSeconds);
    return origin + "/files/" + encodeBase64(payload) + "." + encodeBase64(sign(payload));
}

Result<RmlKit::Rpc::Download> OutputStore::download(const std::string_view token) {
    const std::size_t dot = token.find('.');
    const auto payload = decodeBase64(token.substr(0, dot));
    const auto mac = dot == std::string_view::npos ? std::nullopt : decodeBase64(token.substr(dot + 1));
    if (!payload || !mac || mac->size() != macSize
        || crypto_verify32(reinterpret_cast<const std::uint8_t*>(mac->data()), reinterpret_cast<const std::uint8_t*>(sign(*payload).data())) != 0)
        return fail("bad-link", "The link is not valid.");
    const std::size_t first = payload->find('|');
    const std::size_t last = payload->rfind('|');
    const auto jobId = parseInteger(std::string_view(*payload).substr(0, first));
    const auto expiry = parseInteger(std::string_view(*payload).substr(last + 1));
    if (first == last || !jobId || !expiry)
        return fail("bad-link", "The link is not valid.");
    if (*expiry < clock())
        return fail("expired", "The link expired.");
    const std::string file = payload->substr(first + 1, last - first - 1);
    if (file == sourceFile)
        return sourceZip(*jobId);
    const std::scoped_lock lock(databaseMutex);
    auto job = query(database, "SELECT name, status FROM jobs WHERE id = ?", *jobId);
    if (!job)
        return std::unexpected(job.error());
    const auto found = job->step();
    if (!found)
        return std::unexpected(found.error());
    if (!*found)
        return fail("not-found", "There is no such job.");
    if (file.empty()) {
        if (job->integer(1) != integer(JobStatus::Done))
            return fail("not-ready", "The zip of this job is not ready.");
        return RmlKit::Rpc::Download{.file = dataFolder / "zips" / (std::to_string(*jobId) + ".zip"), .fileName = std::string(job->text(0)) + ".zip"};
    }
    const auto output = exists(database, "SELECT 1 FROM outputs WHERE job = ? AND path = ?", *jobId, file);
    if (!output)
        return std::unexpected(output.error());
    if (!*output)
        return fail("not-found", "The job has no such output.");
    const std::filesystem::path path = relativePath(file);
    return RmlKit::Rpc::Download{.file = dataFolder / "outputs" / std::to_string(*jobId) / path, .fileName = RmlKit::Core::utf8(path.filename())};
}

//! The uploaded files of a job never change, so the zip is made on the first download and kept.
Result<RmlKit::Rpc::Download> OutputStore::sourceZip(const std::int64_t jobId) {
    std::string name;
    std::vector<std::pair<std::string, std::string>> files;
    {
        const std::scoped_lock lock(databaseMutex);
        auto job = query(database, "SELECT name FROM jobs WHERE id = ?", jobId);
        if (!job)
            return std::unexpected(job.error());
        const auto found = job->step();
        if (!found)
            return std::unexpected(found.error());
        if (!*found)
            return fail("not-found", "There is no such job.");
        name = job->text(0);
        auto rows = query(database, "SELECT path, hash FROM job_files WHERE job = ? ORDER BY path", jobId);
        if (!rows)
            return std::unexpected(rows.error());
        while (true) {
            const auto row = rows->step();
            if (!row)
                return std::unexpected(row.error());
            if (!*row)
                break;
            files.emplace_back(rows->text(0), rows->text(1));
        }
    }
    const std::filesystem::path folder = dataFolder / "sources";
    const std::filesystem::path target = folder / (std::to_string(jobId) + ".zip");
    const RmlKit::Rpc::Download download{.file = target, .fileName = name + " files.zip"};
    std::error_code error;
    if (std::filesystem::is_regular_file(target, error))
        return download;
    std::filesystem::create_directories(folder, error);
    const std::filesystem::path partial = folder / (std::to_string(jobId) + "." + std::to_string(clock()) + ".part");
    int code = 0;
    std::unique_ptr<zip_t, ZipDiscard> archive(zip_open(RmlKit::Core::utf8(partial).c_str(), ZIP_CREATE | ZIP_TRUNCATE, &code));
    if (!archive)
        return fail("zip", "The zip cannot be made, libzip error " + std::to_string(code) + ".");
    for (const auto& [path, hash] : files) {
        const std::filesystem::path blob = dataFolder / "blobs" / hash.substr(0, 2) / hash;
        zip_source_t* source = zip_source_file(archive.get(), RmlKit::Core::utf8(blob).c_str(), 0, ZIP_LENGTH_TO_END);
        if (!source)
            return std::unexpected(zipFailure(archive.get()).error());
        const zip_int64_t index = zip_file_add(archive.get(), path.c_str(), source, ZIP_FL_ENC_UTF_8);
        if (index < 0) {
            zip_source_free(source);
            return std::unexpected(zipFailure(archive.get()).error());
        }
        if (zip_set_file_compression(archive.get(), static_cast<zip_uint64_t>(index), ZIP_CM_STORE, 0) != 0)
            return std::unexpected(zipFailure(archive.get()).error());
    }
    if (zip_close(archive.get()) != 0)
        return std::unexpected(zipFailure(archive.get()).error());
    static_cast<void>(archive.release());
    std::filesystem::rename(partial, target, error);
    if (error)
        return fail("io", "The zip cannot be moved: " + error.message());
    return download;
}

//! The files folder of a job holds its uploaded files by their names, as hard links to the blobs, so it takes no more space.
Result<void> OutputStore::linkFiles(const std::int64_t jobId) {
    std::vector<std::pair<std::string, std::string>> files;
    {
        const std::scoped_lock lock(databaseMutex);
        auto rows = query(database, "SELECT path, hash FROM job_files WHERE job = ?", jobId);
        if (!rows)
            return std::unexpected(rows.error());
        while (true) {
            const auto row = rows->step();
            if (!row)
                return std::unexpected(row.error());
            if (!*row)
                break;
            files.emplace_back(rows->text(0), rows->text(1));
        }
    }
    const std::string job = std::to_string(jobId);
    const std::filesystem::path target = dataFolder / "files" / job;
    const std::filesystem::path partial = dataFolder / "files" / (job + ".part");
    std::error_code error;
    std::filesystem::remove_all(partial, error);
    std::filesystem::create_directories(partial, error);
    for (const auto& [path, hash] : files) {
        if (error)
            break;
        const std::filesystem::path blob = dataFolder / "blobs" / hash.substr(0, 2) / hash;
        const std::filesystem::path link = partial / relativePath(path);
        std::filesystem::create_directories(link.parent_path(), error);
        if (!error)
            std::filesystem::create_hard_link(blob, link, error);
    }
    if (!error)
        std::filesystem::remove_all(target, error);
    if (!error)
        std::filesystem::rename(partial, target, error);
    if (!error)
        std::filesystem::remove(dataFolder / "sources" / (job + ".zip"), error);
    if (error) {
        std::error_code ignored;
        std::filesystem::remove_all(partial, ignored);
        return fail("io", "The files folder of job " + job + " cannot be made: " + error.message());
    }
    return {};
}

void OutputStore::pack(const std::int64_t jobId) {
    {
        const std::scoped_lock lock(queueMutex);
        queue.push_back(jobId);
    }
    queued.notify_one();
}

Result<void> OutputStore::removeJob(const std::int64_t jobId) {
    const std::string job = std::to_string(jobId);
    const std::filesystem::path zips = dataFolder / "zips";
    for (const std::filesystem::path& path : {dataFolder / "outputs" / job, dataFolder / "output-parts" / job, zips / (job + ".zip"),
                                              zips / (job + ".zip.part"), dataFolder / "sources" / (job + ".zip"), dataFolder / "files" / job}) {
        std::error_code error;
        std::filesystem::remove_all(path, error);
        if (error)
            return fail("io", "The files of job " + job + " cannot be removed: " + error.message());
    }
    return {};
}

void OutputStore::work(const std::stop_token& stop) {
    while (true) {
        std::int64_t jobId = 0;
        {
            std::unique_lock lock(queueMutex);
            if (!queued.wait(lock, stop, [this] {
                    return !queue.empty();
                }))
                return;
            jobId = queue.front();
            queue.pop_front();
        }
        const auto written = writeZip(jobId, stop);
        if (stop.stop_requested())
            return;
        if (!written)
            std::fprintf(stderr, "The zip of job %lld fails: %s\n", static_cast<long long>(jobId), written.error().message.c_str());
        const JobStatus status = written ? JobStatus::Done : JobStatus::Failed;
        server.post([this, jobId, status] {
            finishPacking(jobId, status);
        });
    }
}

Result<void> OutputStore::writeZip(const std::int64_t jobId, const std::stop_token& stop) {
    std::vector<std::string> paths;
    {
        const std::scoped_lock lock(databaseMutex);
        auto outputs = query(database, "SELECT path FROM outputs WHERE job = ? ORDER BY path", jobId);
        if (!outputs)
            return std::unexpected(outputs.error());
        while (true) {
            const auto row = outputs->step();
            if (!row)
                return std::unexpected(row.error());
            if (!*row)
                break;
            paths.emplace_back(outputs->text(0));
        }
    }
    const std::filesystem::path folder = dataFolder / "zips";
    const std::filesystem::path target = folder / (std::to_string(jobId) + ".zip");
    const std::filesystem::path partial = folder / (std::to_string(jobId) + ".zip.part");
    std::error_code error;
    std::filesystem::create_directories(folder, error);
    std::filesystem::remove(partial, error);
    int code = 0;
    std::unique_ptr<zip_t, ZipDiscard> archive(zip_open(RmlKit::Core::utf8(partial).c_str(), ZIP_CREATE | ZIP_EXCL, &code));
    if (!archive)
        return fail("zip", "The zip cannot be made, libzip error " + std::to_string(code) + ".");
    const std::filesystem::path outputs = dataFolder / "outputs" / std::to_string(jobId);
    for (const std::string& path : paths) {
        zip_source_t* source = zip_source_file(archive.get(), RmlKit::Core::utf8(outputs / relativePath(path)).c_str(), 0, ZIP_LENGTH_TO_END);
        if (!source)
            return zipFailure(archive.get());
        const zip_int64_t index = zip_file_add(archive.get(), path.c_str(), source, ZIP_FL_ENC_UTF_8);
        if (index < 0) {
            zip_source_free(source);
            return zipFailure(archive.get());
        }
        if (zip_set_file_compression(archive.get(), static_cast<zip_uint64_t>(index), ZIP_CM_STORE, 0) != 0)
            return zipFailure(archive.get());
    }
    std::stop_token cancel = stop;
    zip_register_cancel_callback_with_state(
        archive.get(),
        [](zip_t*, void* state) {
            return static_cast<std::stop_token*>(state)->stop_requested() ? 1 : 0;
        },
        nullptr, &cancel);
    if (zip_close(archive.get()) != 0)
        return zipFailure(archive.get());
    static_cast<void>(archive.release());
    std::filesystem::rename(partial, target, error);
    if (error)
        return fail("io", "The zip cannot be moved: " + error.message());
    return {};
}

void OutputStore::finishPacking(const std::int64_t jobId, const JobStatus status) {
    std::unique_lock lock(databaseMutex);
    const auto finished =
        run(database, "UPDATE jobs SET status = ?, finished = ? WHERE id = ? AND status = ?", integer(status), clock(), jobId, integer(JobStatus::Packing));
    lock.unlock();
    if (!finished) {
        std::fprintf(stderr, "The job %lld cannot finish: %s\n", static_cast<long long>(jobId), finished.error().message.c_str());
        return;
    }
    scheduler.announceJob(jobId);
}

}
