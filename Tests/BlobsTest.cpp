#include <array>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>
#include <vector>

#include <doctest/doctest.h>
#include <monocypher.h>

#include "Server/Blobs/BlobStore.h"
#include "Server/Blobs/JobService.h"
#include "Server/Output/OutputStore.h"
#include "Server/Scheduler/Scheduler.h"

using namespace Rendavia;
using namespace Rendavia::Server;
using RmlKit::Rpc::authorize;
using RmlKit::Rpc::Server;
using RmlKit::Rpc::Session;

namespace {

template <typename Value>
void ensure(const Value& value) {
    const bool ok = static_cast<bool>(value);
    if constexpr (requires { value.error().message; })
        if (!ok)
            FAIL_CHECK(value.error().message);
    CHECK(ok);
    if (!ok)
        std::abort();
}

std::string blake2b(const std::string& bytes) {
    std::array<std::uint8_t, 32> hash{};
    crypto_blake2b(hash.data(), hash.size(), reinterpret_cast<const std::uint8_t*>(bytes.data()), bytes.size());
    std::string text;
    for (const std::uint8_t byte : hash) {
        std::array<char, 3> digits{};
        std::snprintf(digits.data(), digits.size(), "%02x", byte);
        text += digits.data();
    }
    return text;
}

void write(const std::filesystem::path& path, const std::string& bytes) {
    std::ofstream(path, std::ios::binary) << bytes;
}

std::filesystem::path freshFolder() {
    const std::filesystem::path folder = std::filesystem::temp_directory_path() / "RendaviaBlobsTest";
    std::filesystem::remove_all(folder);
    std::filesystem::create_directories(folder);
    return folder;
}

struct Fixture {
    std::filesystem::path data = freshFolder();
    std::int64_t now = 1000;
    Database database;
    RmlKit::Rpc::Server server;
    Scheduler scheduler{database, server, [this] {
                            return now;
                        }};
    OutputStore outputs{server, scheduler, data, "https://server", [this] {
                            return now;
                        }};
    BlobStore blobs{database, outputs, scheduler, data};
    JobService jobs{database, scheduler, [this] {
                        return now;
                    }};
    std::unique_ptr<Session> ann = person("ann", Role::User);
    std::unique_ptr<Session> bob = person("bob", Role::User);
    std::unique_ptr<Session> ada = person("ada", Role::Admin);

    Fixture() {
        ensure(database.open((data / "db.sqlite").string()));
        ensure(database.execute("INSERT INTO users VALUES ('ann', 'h', 0, 0, 0), ('bob', 'h', 0, 0, 0), ('ada', 'h', 1, 0, 0), ('old', 'h', 0, 0, 1);"
                                "INSERT INTO nodes VALUES (1, 'bob', 'trusted', 'k1', 'RTX', 1, 1, 1, 0), (2, 'bob', 'untrusted', 'k2', 'RTX', 1, 1, 0, 0), "
                                "(3, 'bob', 'pending', 'k3', 'RTX', 1, 0, 1, 0), (4, 'ann', 'own', 'k4', 'RTX', 1, 1, 0, 0)"));
        ensure(blobs.open(data / "db.sqlite"));
        write(data / "key", std::string(32, 'k'));
        ensure(outputs.open((data / "db.sqlite").string(), data / "key"));
        jobs.onFilesChanged([this](const std::int64_t job) {
            ensure(outputs.linkFiles(job));
        });
    }

    std::unique_ptr<Session> person(const std::string& name, const Role role) {
        auto session = std::make_unique<Session>(server, std::weak_ptr<hv::WebSocketChannel>{});
        session->login(name, role);
        return session;
    }

    static PersonCaller caller(Session& session) { return *authorize<PersonCaller>(session); }

    std::string upload(Session& session, const std::string& bytes) {
        const std::string hash = blake2b(bytes);
        const auto target = blobs.uploadTarget(session, hash, static_cast<std::int64_t>(bytes.size()));
        ensure(target);
        write(*target, bytes);
        ensure(blobs.commit(session, hash, *target));
        return hash;
    }

    std::int64_t integer(const std::string& sql) {
        auto statement = database.prepare(sql);
        ensure(statement);
        ensure(statement->step().value_or(false));
        return statement->integer(0);
    }

    std::int64_t createJob(const std::vector<FileEntry>& files) {
        const auto id = jobs.createJob(caller(*ann), "scene", files, "scene.blend", 1);
        ensure(id);
        return *id;
    }
};

}

TEST_CASE("an upload is stored under its hash only when the bytes match") {
    Fixture fixture;
    const std::string hash = blake2b("blend bytes");
    const auto before = fixture.blobs.missingBlobs({hash});
    ensure(before);
    CHECK(*before == std::vector<std::string>{hash});
    CHECK(fixture.upload(*fixture.ann, "blend bytes") == hash);
    CHECK(std::filesystem::exists(fixture.data / "blobs" / hash.substr(0, 2) / hash));
    const auto after = fixture.blobs.missingBlobs({hash});
    ensure(after);
    CHECK(after->empty());
    CHECK(fixture.integer("SELECT size FROM blobs") == 11);

    const std::string other = blake2b("other");
    const auto target = fixture.blobs.uploadTarget(*fixture.ann, other, 5);
    ensure(target);
    write(*target, "wrong");
    CHECK(fixture.blobs.commit(*fixture.ann, other, *target).error().code == "bad-hash");
    CHECK(!std::filesystem::exists(*target));

    CHECK(!fixture.blobs.missingBlobs({"ABC"}));
    CHECK(!fixture.blobs.uploadTarget(*fixture.ann, "../x", 1));
    Session anonymous(fixture.server, {});
    CHECK(fixture.blobs.uploadTarget(anonymous, other, 5).error().code == "unauthorized");
    CHECK(fixture.blobs.uploadTarget(anonymous, "job/1/a.png", 5).error().code == "unauthorized");
}

TEST_CASE("createJob checks its files and counts the blob references") {
    Fixture fixture;
    const std::string blend = fixture.upload(*fixture.ann, "blend");
    const std::string texture = fixture.upload(*fixture.ann, "texture");
    const auto create = [&](std::vector<FileEntry> files, std::string blendPath = "scene.blend") {
        return fixture.jobs.createJob(Fixture::caller(*fixture.ann), "scene", files, blendPath, 1);
    };
    CHECK(create({{"scene.blend", blend, 5}}, "other.blend").error().code == "bad-path");
    CHECK(create({{"../scene.blend", blend, 5}}).error().code == "bad-path");
    CHECK(create({{"scene.blend", blend, 5}, {"scene.blend", blend, 5}}).error().code == "bad-path");
    CHECK(create({{"scene.blend", blend, 4}}).error().code == "bad-size");
    CHECK(create({{"scene.blend", blake2b("absent"), 6}}).error().code == "missing-blob");
    CHECK(fixture.integer("SELECT COUNT(*) FROM jobs") == 0);

    const std::int64_t id = fixture.createJob({{"scene.blend", blend, 5}, {"tex/a.png", texture, 7}, {"tex/b.png", texture, 7}});
    CHECK(fixture.integer("SELECT status FROM jobs") == static_cast<std::int64_t>(JobStatus::Inspecting));
    CHECK(fixture.integer("SELECT SUM(refs) FROM blobs") == 2);
    fixture.createJob({{"scene.blend", blend, 5}});
    CHECK(fixture.integer("SELECT refs FROM blobs WHERE size = 5") == 2);

    for (const std::int64_t node : {0, 2, 3, 5})
        CHECK(fixture.jobs.createJob(Fixture::caller(*fixture.ann), "scene", {{"scene.blend", blend, 5}}, "scene.blend", node).error().code
              == "node-not-available");
    ensure(fixture.jobs.createJob(Fixture::caller(*fixture.ann), "scene", {{"scene.blend", blend, 5}}, "scene.blend", 4));
    CHECK(fixture.integer("SELECT node FROM jobs ORDER BY id DESC LIMIT 1") == 4);
    const auto names = fixture.jobs.userNames(Fixture::caller(*fixture.ann));
    ensure(names);
    CHECK(*names == std::vector<std::string>{"ada", "ann", "bob"});

    const auto detail = fixture.jobs.job(Fixture::caller(*fixture.ada), id);
    ensure(detail);
    CHECK(detail->summary.owner == "ann");
    CHECK(fixture.jobs.job(Fixture::caller(*fixture.bob), id).error().code == "not-found");
    const auto mine = fixture.jobs.myJobs(Fixture::caller(*fixture.ann));
    ensure(mine);
    CHECK(mine->size() == 3);
    const auto theirs = fixture.jobs.myJobs(Fixture::caller(*fixture.bob));
    ensure(theirs);
    CHECK(theirs->empty());
}

TEST_CASE("a job shows its outputs and task logs, cancels, retries its open frames and renders again from the inspection") {
    Fixture fixture;
    const std::string blend = fixture.upload(*fixture.ann, "blend");
    const std::int64_t id = fixture.createJob({{"scene.blend", blend, 5}});
    ensure(
        fixture.database.execute("UPDATE jobs SET status = 3, report = '{\"blendPath\":\"scene.blend\",\"engine\":\"Cycles\",\"frameStart\":1,"
                                 "\"frameEnd\":4,\"frameStep\":1,\"width\":8,\"height\":8,\"outputFormat\":\"PNG\",\"video\":false,\"missing\":[]}';"
                                 "INSERT INTO tasks (job, frame_start, frame_end, status, attempts, log) VALUES (1, 1, 2, 2, 1, 'ok'), (1, 3, 4, 0, 1, NULL);"
                                 "INSERT INTO outputs VALUES (1, 'scene_0001.png', 3)"));
    const auto detail = fixture.jobs.job(Fixture::caller(*fixture.ann), id);
    ensure(detail);
    CHECK(detail->summary.framesDone == 2);
    CHECK(detail->report.frameEnd == 4);
    CHECK(detail->outputs == std::vector<std::string>{"scene_0001.png"});
    CHECK(detail->log == "Frames 1-2:\nok\n");

    CHECK(fixture.jobs.cancelJob(Fixture::caller(*fixture.bob), id).error().code == "not-found");
    CHECK(fixture.jobs.resubmitJob(Fixture::caller(*fixture.ann), id).error().code == "bad-state");
    ensure(fixture.jobs.cancelJob(Fixture::caller(*fixture.ada), id));
    CHECK(fixture.integer("SELECT status FROM jobs") == static_cast<std::int64_t>(JobStatus::Cancelled));
    CHECK(fixture.integer("SELECT COUNT(*) FROM tasks WHERE status = 3") == 1);
    CHECK(fixture.jobs.cancelJob(Fixture::caller(*fixture.ann), id).error().code == "bad-state");
    CHECK(fixture.jobs.resubmitJob(Fixture::caller(*fixture.bob), id).error().code == "not-found");
    ensure(fixture.database.execute("INSERT INTO nodes VALUES (7, 'bob', 'pc', 'k', 'RTX', 1, 1, 0, 0); INSERT INTO job_accepts VALUES (1, 7)"));

    ensure(fixture.jobs.resubmitJob(Fixture::caller(*fixture.ann), id));
    CHECK(fixture.integer("SELECT status FROM jobs WHERE finished IS NULL") == static_cast<std::int64_t>(JobStatus::Waiting));
    CHECK(fixture.integer("SELECT COUNT(*) FROM tasks WHERE status = 0 AND attempts = 0 AND log IS NULL") == 1);
    CHECK(fixture.integer("SELECT COUNT(*) FROM tasks WHERE status = 2 AND log = 'ok'") == 1);
    CHECK(fixture.integer("SELECT COUNT(*) FROM outputs") == 1);
    CHECK(fixture.jobs.resubmitJob(Fixture::caller(*fixture.ann), id).error().code == "bad-state");

    ensure(fixture.database.execute("UPDATE tasks SET status = 2; UPDATE jobs SET status = 6"));
    ensure(fixture.jobs.resubmitJob(Fixture::caller(*fixture.ada), id));
    CHECK(fixture.integer("SELECT status FROM jobs") == static_cast<std::int64_t>(JobStatus::Packing));

    ensure(fixture.database.execute("UPDATE jobs SET status = 5"));
    ensure(fixture.jobs.resubmitJob(Fixture::caller(*fixture.ann), id));
    CHECK(fixture.integer("SELECT status FROM jobs WHERE report IS NULL AND finished IS NULL") == static_cast<std::int64_t>(JobStatus::Inspecting));
    CHECK(fixture.integer("SELECT COUNT(*) FROM tasks") + fixture.integer("SELECT COUNT(*) FROM outputs") == 0);
    CHECK(fixture.integer("SELECT COUNT(*) FROM job_accepts") == 1);
}

TEST_CASE("a node downloads only the blobs of a job that it holds a lease on") {
    Fixture fixture;
    const std::string blend = fixture.upload(*fixture.ann, "blend");
    const std::string other = fixture.upload(*fixture.ann, "other");
    fixture.createJob({{"scene.blend", blend, 5}});
    ensure(fixture.database.execute("INSERT INTO nodes VALUES (7, 'bob', 'pc', 'k', 'RTX', 1, 1, 0, 0);"
                                    "INSERT INTO tasks (job, frame_start, frame_end, status, node, attempts) VALUES (1, 1, 1, 0, NULL, 0)"));
    Session node(fixture.server, {});
    node.login("bob", Role::Node, std::int64_t{7});
    CHECK(fixture.blobs.downloadSource(node, blend).error().code == "unauthorized");
    ensure(fixture.database.execute("UPDATE tasks SET status = 1, node = 7"));
    const auto path = fixture.blobs.downloadSource(node, blend);
    ensure(path);
    CHECK(*path == fixture.blobs.blobPath(blend));
    CHECK(fixture.blobs.downloadSource(node, other).error().code == "unauthorized");
    CHECK(fixture.blobs.downloadSource(*fixture.bob, blend).error().code == "unauthorized");
}

TEST_CASE("cleanup removes old blobs without references and stale partial uploads") {
    Fixture fixture;
    const std::string used = fixture.upload(*fixture.ann, "blend");
    const std::string unused = fixture.upload(*fixture.ann, "unused");
    fixture.createJob({{"scene.blend", used, 5}});
    const auto partial = fixture.blobs.uploadTarget(*fixture.ann, blake2b("partial"), 7);
    ensure(partial);
    write(*partial, "par");

    ensure(fixture.blobs.removeUnused(std::filesystem::file_time_type::clock::now() - std::chrono::hours(1)));
    CHECK(fixture.integer("SELECT COUNT(*) FROM blobs") == 2);
    CHECK(std::filesystem::exists(*partial));

    ensure(fixture.blobs.removeUnused(std::filesystem::file_time_type::clock::now() + std::chrono::hours(1)));
    CHECK(fixture.integer("SELECT COUNT(*) FROM blobs") == 1);
    CHECK(std::filesystem::exists(fixture.blobs.blobPath(used)));
    CHECK(!std::filesystem::exists(fixture.blobs.blobPath(unused)));
    CHECK(!std::filesystem::exists(*partial));
}

TEST_CASE("a job keeps its uploaded files by their names in a folder of hard links to the blobs") {
    Fixture fixture;
    const std::string blend = fixture.upload(*fixture.ann, "blend");
    const std::string texture = fixture.upload(*fixture.ann, "texture");
    const std::int64_t id = fixture.createJob({{"scene.blend", blend, 5}, {"tex/a.png", texture, 7}, {"tex/b.png", texture, 7}});
    const std::filesystem::path folder = fixture.data / "files" / std::to_string(id);
    std::ifstream file(folder / "tex/a.png", std::ios::binary);
    CHECK(std::string(std::istreambuf_iterator<char>(file), {}) == "texture");
    CHECK(std::filesystem::hard_link_count(folder / "scene.blend") == 2);
    CHECK(std::filesystem::hard_link_count(folder / "tex/b.png") == 3);
    std::filesystem::remove_all(folder);
    ensure(fixture.outputs.linkFiles(id));
    CHECK(std::filesystem::is_regular_file(folder / "tex/b.png"));
    ensure(fixture.outputs.removeJob(id));
    CHECK(!std::filesystem::exists(folder));
    CHECK(std::filesystem::exists(fixture.data / "blobs" / texture.substr(0, 2) / texture));
}

TEST_CASE("the owner renders a job that needs a fix without its missing files") {
    Fixture fixture;
    const std::string blend = fixture.upload(*fixture.ann, "blend");
    const std::int64_t id = fixture.createJob({{"scene.blend", blend, 5}});
    CHECK(fixture.jobs.renderAnyway(Fixture::caller(*fixture.ann), id).error().code == "bad-state");
    ensure(fixture.database.execute("UPDATE jobs SET status = " + std::to_string(static_cast<int>(JobStatus::NeedsFix)) + ", report = '{}'"));
    CHECK(fixture.jobs.renderAnyway(Fixture::caller(*fixture.bob), id).error().code == "not-found");
    ensure(fixture.jobs.renderAnyway(Fixture::caller(*fixture.ann), id));
    CHECK(fixture.integer("SELECT status FROM jobs") == static_cast<std::int64_t>(JobStatus::Waiting));
    CHECK(fixture.integer("SELECT report IS NOT NULL FROM jobs") == 1);
}

TEST_CASE("the owner adds the linked files to a job that needs a fix, and the server inspects it again") {
    Fixture fixture;
    const std::string blend = fixture.upload(*fixture.ann, "blend");
    const std::string texture = fixture.upload(*fixture.ann, "texture");
    const std::int64_t id = fixture.createJob({{"scene.blend", blend, 5}});
    const auto add = [&](Session& session, std::vector<FileEntry> files) {
        return fixture.jobs.addJobFiles(Fixture::caller(session), id, files);
    };
    CHECK(add(*fixture.ann, {{"tex/a.png", texture, 7}}).error().code == "bad-state");
    ensure(fixture.database.execute("UPDATE jobs SET status = " + std::to_string(static_cast<int>(JobStatus::NeedsFix)) + ", report = '{}'"));
    CHECK(add(*fixture.bob, {{"tex/a.png", texture, 7}}).error().code == "not-found");
    CHECK(add(*fixture.ann, {{"../a.png", texture, 7}}).error().code == "bad-path");
    CHECK(add(*fixture.ann, {{"scene.blend", texture, 7}}).error().code == "bad-path");
    CHECK(add(*fixture.ann, {{"tex/a.png", texture, 6}}).error().code == "bad-size");
    CHECK(fixture.integer("SELECT COUNT(*) FROM job_files") == 1);
    CHECK(fixture.integer("SELECT refs FROM blobs WHERE size = 7") == 0);

    ensure(add(*fixture.ann, {{"tex/a.png", texture, 7}, {"linked/b.png", texture, 7}}));
    CHECK(fixture.integer("SELECT COUNT(*) FROM job_files") == 3);
    CHECK(fixture.integer("SELECT refs FROM blobs WHERE size = 7") == 1);
    CHECK(fixture.integer("SELECT status FROM jobs") == static_cast<std::int64_t>(JobStatus::Inspecting));
    CHECK(fixture.integer("SELECT report IS NULL FROM jobs") == 1);
    CHECK(std::filesystem::is_regular_file(fixture.data / "files" / std::to_string(id) / "linked/b.png"));

    ensure(fixture.database.execute("UPDATE jobs SET status = " + std::to_string(static_cast<int>(JobStatus::NeedsFix)) + ", report = '{}'"));
    CHECK(add(*fixture.ann, {{"tex/a.png", blend, 5}}).error().code == "bad-path");
    ensure(add(*fixture.ann, {{"tex/a.png", texture, 7}, {"tex/c.png", texture, 7}}));
    CHECK(fixture.integer("SELECT COUNT(*) FROM job_files") == 4);
    CHECK(fixture.integer("SELECT refs FROM blobs WHERE size = 7") == 1);
}
