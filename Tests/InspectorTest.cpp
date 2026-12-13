#include <chrono>
#include <condition_variable>
#include <cstdlib>
#include <filesystem>
#include <mutex>
#include <set>
#include <string>
#include <utility>

#include <doctest/doctest.h>

#include "Hub/Database/Database.h"
#include "Hub/Inspect/Inspector.h"

using namespace Rendavia;
using namespace Rendavia::Hub;

namespace {

const std::filesystem::path selfTest = std::filesystem::path(__FILE__).parent_path().parent_path() / "RenderImage" / "SelfTest";

std::string image() {
    const char* value = std::getenv("RENDAVIA_IMAGE");
    return value ? value : "ghcr.io/ka1serm/rendavia-render:blender-5.3.1-noorray-0.1.5";
}

class JobFixture final {
public:
    JobFixture() {
        std::filesystem::remove_all(data);
        std::filesystem::create_directories(data);
        CHECK(database.open((data / "rendavia.sqlite").string()));
        CHECK(database.execute("INSERT INTO users VALUES ('ann', '', 0, 0, 0)"));
    }

    std::int64_t addJob(const std::string& blendPath, const std::filesystem::path& source, const std::string& hash) {
        const std::filesystem::path blob = data / "blobs" / hash.substr(0, 2) / hash;
        std::filesystem::create_directories(blob.parent_path());
        std::filesystem::copy_file(source, blob, std::filesystem::copy_options::overwrite_existing);
        auto blobRow = database.prepare("INSERT OR IGNORE INTO blobs VALUES (?, ?, 1)");
        CHECK((blobRow && blobRow->bind(hash, static_cast<std::int64_t>(std::filesystem::file_size(blob))) && blobRow->run()));
        auto job = database.prepare("INSERT INTO jobs (owner, name, status, blend_path, image_digest, renderers, created) VALUES ('ann', ?, ?, ?, ?, 0, 0)");
        CHECK((job && job->bind(blendPath, std::to_underlying(JobStatus::Inspecting), blendPath, image()) && job->run()));
        const std::int64_t jobId = database.lastInsertId();
        auto file = database.prepare("INSERT INTO job_files VALUES (?, ?, ?, 0)");
        CHECK((file && file->bind(jobId, blendPath, hash) && file->run()));
        return jobId;
    }

    std::pair<JobStatus, std::string> result(std::int64_t jobId) {
        auto statement = database.prepare("SELECT status, report FROM jobs WHERE id = ?");
        CHECK((statement && statement->bind(jobId) && statement->step().value_or(false)));
        return {static_cast<JobStatus>(statement->integer(0)), std::string(statement->text(1))};
    }

    const std::filesystem::path data = std::filesystem::temp_directory_path() / "RendaviaInspectorTest";
    Database database;
};

}

TEST_CASE("the inspector sets each job to Waiting or NeedsFix with the report of the real image") {
    JobFixture fixture;
    const std::int64_t cycles = fixture.addJob("Cycles.blend", selfTest / "Cycles.blend", std::string(64, 'a'));
    const std::int64_t missingVdb = fixture.addJob("MissingVdb/MissingVdb.blend", selfTest / "MissingVdb" / "MissingVdb.blend", std::string(64, 'b'));
    std::mutex mutex;
    std::condition_variable changed;
    std::set<std::int64_t> finished;
    Inspector inspector(fixture.data / "rendavia.sqlite", fixture.data, [&](std::int64_t jobId) {
        const std::scoped_lock lock(mutex);
        finished.insert(jobId);
        changed.notify_all();
    });
    const auto started = inspector.start();
    CHECK(started);
    if (!started)
        return;
    const std::int64_t gone = fixture.addJob("Gone.blend", selfTest / "Eevee.blend", std::string(64, 'c'));
    std::filesystem::remove(fixture.data / "blobs" / "cc" / std::string(64, 'c'));
    inspector.inspect(gone);
    {
        std::unique_lock lock(mutex);
        const bool allFinished = changed.wait_for(lock, std::chrono::minutes(5), [&] {
            return finished.size() == 3;
        });
        CHECK(allFinished);
        if (!allFinished)
            return;
    }

    const auto [cyclesStatus, cyclesJson] = fixture.result(cycles);
    CHECK(cyclesStatus == JobStatus::Waiting);
    const auto cyclesReport = readReport(cyclesJson);
    CHECK(cyclesReport);
    if (!cyclesReport)
        return;
    CHECK(cyclesReport->blendPath == "Cycles.blend");
    CHECK(cyclesReport->engine == Engine::Cycles);
    CHECK(cyclesReport->width > 0);
    CHECK(cyclesReport->missing.empty());

    const auto [vdbStatus, vdbJson] = fixture.result(missingVdb);
    CHECK(vdbStatus == JobStatus::NeedsFix);
    const auto vdbReport = readReport(vdbJson);
    CHECK(vdbReport);
    if (!vdbReport)
        return;
    CHECK(!vdbReport->missing.empty());
    if (vdbReport->missing.empty())
        return;
    CHECK(vdbReport->missing.front().path == "MissingVdb/vdb/smoke_0001.vdb");
    CHECK(!vdbReport->missing.front().outsideProject);

    CHECK(fixture.result(gone).first == JobStatus::Failed);
    CHECK(!std::filesystem::exists(fixture.data / "inspect" / std::to_string(cycles)));
}

TEST_CASE("readReport reads enums as strings and refuses unknown fields") {
    const auto report = readReport(
        R"({"blendPath":"a.blend","engine":"NoorRay","frameStart":1,"frameEnd":4,"frameStep":1,"width":8,"height":8,"outputFormat":"PNG","video":false,"missing":[{"path":"/x.vdb","absolute":true,"outsideProject":true}]})");
    CHECK(report);
    if (!report)
        return;
    CHECK(report->engine == Engine::NoorRay);
    CHECK(report->frameEnd == 4);
    CHECK(report->missing.front().absolute);
    CHECK(!readReport(R"({"engine":"Unknown"})"));
    CHECK(!readReport(R"({"extra":1})"));
}
