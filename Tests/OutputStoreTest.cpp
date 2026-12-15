#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>
#include <thread>

#include <doctest/doctest.h>
#include <zip.h>

#include "Server/Output/OutputStore.h"
#include "Server/Scheduler/Scheduler.h"

using namespace Rendavia;
using Rendavia::Server::Database;
using Rendavia::Server::OutputStore;
using Rendavia::Server::PersonCaller;
using Rendavia::Server::Scheduler;
using RmlKit::Rpc::authorize;
using RmlKit::Rpc::Server;
using RmlKit::Rpc::ServerOptions;
using RmlKit::Rpc::Session;

namespace {

template <typename Value>
void ensure(const Value& value) {
    const bool ok = static_cast<bool>(value);
    CHECK(ok);
    if (!ok)
        std::abort();
}

void writeFile(const std::filesystem::path& path, const std::string& text) {
    std::filesystem::create_directories(path.parent_path());
    std::ofstream(path, std::ios::binary) << text;
}

std::string readFile(const std::filesystem::path& path) {
    std::ifstream file(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};
}

struct Fixture {
    std::filesystem::path folder = std::filesystem::temp_directory_path() / ("rendavia-output-" + std::to_string(std::rand()));
    std::string databasePath = (folder / "db.sqlite").string();
    Database database;
    RmlKit::Rpc::Server server{ServerOptions{.port = 19633, .threads = 1, .workers = 1}};
    std::int64_t now = 1000;
    Scheduler scheduler{database, server, [this] {
                            return now;
                        }};
    OutputStore outputs{server, scheduler, folder, "https://server", [this] {
                            return now;
                        }};

    Fixture() {
        std::filesystem::remove_all(folder);
        std::filesystem::create_directories(folder);
        writeFile(folder / "key", std::string(32, 'k'));
        ensure(database.open(databasePath));
        ensure(database.execute("INSERT INTO users VALUES ('ada', 'h', 1, 0, 0), ('bob', 'h', 0, 0, 0), ('eve', 'h', 0, 0, 0);"
                                "INSERT INTO nodes VALUES (1, 'bob', 'pc', 'k1', 'RTX', 1, 1, 0, 0), (2, 'eve', 'pc', 'k2', 'RTX', 1, 1, 0, 0);"
                                "INSERT INTO jobs (id, owner, name, status, blend_path, renderers, created) "
                                "VALUES (7, 'bob', 'scene', 3, 'a.blend', 0, 1);"
                                "INSERT INTO tasks VALUES (1, 7, 1, 2, 1, 1, 1100, 1, NULL, NULL);"));
        ensure(outputs.open(databasePath, folder / "key"));
    }

    ~Fixture() { std::filesystem::remove_all(folder); }

    std::unique_ptr<Session> person(const std::string& name) {
        auto session = std::make_unique<Session>(server, std::weak_ptr<hv::WebSocketChannel>{});
        session->login(name, name == "ada" ? Role::Admin : Role::User);
        return session;
    }

    std::string link(const std::string& name, const std::string& file) {
        const auto session = person(name);
        const auto url = outputs.downloadLink(*authorize<PersonCaller>(*session), 7, file);
        return url ? *url : url.error().code;
    }

    void upload(const std::string& path, const std::string& content) {
        const std::string key = "job/7/" + path;
        const auto target = outputs.uploadTarget(1, key, static_cast<std::int64_t>(content.size()));
        ensure(target);
        writeFile(*target, content);
        ensure(outputs.commit(1, key, *target));
    }

    std::int64_t status() {
        auto statement = database.prepare("SELECT status FROM jobs WHERE id = 7");
        ensure(statement);
        ensure(statement->step());
        return statement->integer(0);
    }
};

}

TEST_CASE("an output upload needs a current lease and a relative path") {
    Fixture fixture;
    for (const char* key :
         {"job/7/../x.png", "job/7//x.png", "job/7/./x.png", "job/7/", "job/7", "job/x/a.png", "blob/7/a.png", "job/7/C:\\a.png", "job/7/a/..", "job//a.png"})
        CHECK(fixture.outputs.uploadTarget(1, key, 1).error().code == "bad-key");
    CHECK(fixture.outputs.uploadTarget(2, "job/7/a.png", 1).error().code == "forbidden");
    CHECK(fixture.outputs.uploadTarget(1, "job/8/a.png", 1).error().code == "forbidden");
    CHECK(fixture.outputs.uploadTarget(1, "job/7/a.png", -1).error().code == "bad-request");
    fixture.now = 1101;
    CHECK(fixture.outputs.uploadTarget(1, "job/7/a.png", 1).error().code == "forbidden");
    //! A node that is connected holds its lease without an end.
    ensure(fixture.database.execute("UPDATE tasks SET lease_until = NULL"));
    CHECK(fixture.outputs.uploadTarget(1, "job/7/a.png", 1).has_value());
    ensure(fixture.database.execute("UPDATE tasks SET lease_until = 1100"));
    fixture.now = 1000;
    fixture.upload("frames/a_0001.png", "png");
    CHECK(readFile(fixture.folder / "outputs/7/frames/a_0001.png") == "png");
    auto row = fixture.database.prepare("SELECT path, size FROM outputs WHERE job = 7");
    ensure(row);
    ensure(*row->step());
    CHECK(row->text(0) == "frames/a_0001.png");
    CHECK(row->integer(1) == 3);
}

TEST_CASE("a download link is for the owner or an admin and expires after ten minutes") {
    Fixture fixture;
    fixture.upload("a.png", "png");
    CHECK(fixture.link("eve", "a.png") == "not-found");
    CHECK(fixture.link("bob", "b.png") == "not-found");
    CHECK(fixture.link("bob", "") == "not-ready");
    const std::string url = fixture.link("ada", "a.png");
    ensure(url.starts_with("https://server/files/"));
    const std::string token = url.substr(std::string_view("https://server/files/").size());
    const auto download = fixture.outputs.download(token);
    ensure(download);
    CHECK(download->file == fixture.folder / "outputs/7/a.png");
    CHECK(download->fileName == "a.png");
    std::string forged = token;
    forged[1] = forged[1] == 'A' ? 'B' : 'A';
    CHECK(fixture.outputs.download(forged).error().code == "bad-link");
    CHECK(fixture.outputs.download("x").error().code == "bad-link");
    fixture.now += OutputStore::linkSeconds + 1;
    CHECK(fixture.outputs.download(token).error().code == "expired");
}

TEST_CASE("packing writes a store-mode zip and sets the job to done") {
    Fixture fixture;
    fixture.upload("a_0001.png", "first");
    fixture.upload("sub/a_0002.png", "second");
    ensure(fixture.database.execute("UPDATE jobs SET status = 4 WHERE id = 7"));
    ensure(fixture.outputs.serve());
    std::thread running([&] {
        fixture.server.run();
    });
    fixture.outputs.pack(7);
    for (int attempt = 0; attempt < 500 && fixture.status() != static_cast<std::int64_t>(JobStatus::Done); ++attempt)
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    fixture.server.stop();
    running.join();
    CHECK(fixture.status() == static_cast<std::int64_t>(JobStatus::Done));
    int error = 0;
    zip_t* archive = zip_open((fixture.folder / "zips/7.zip").string().c_str(), ZIP_RDONLY, &error);
    ensure(archive != nullptr);
    CHECK(zip_get_num_entries(archive, 0) == 2);
    zip_stat_t stat;
    zip_stat_init(&stat);
    ensure(zip_stat(archive, "sub/a_0002.png", 0, &stat) == 0);
    CHECK(stat.comp_method == ZIP_CM_STORE);
    CHECK(stat.size == 6);
    zip_close(archive);
    const auto session = fixture.person("bob");
    const auto url = fixture.outputs.downloadLink(*authorize<PersonCaller>(*session), 7, "");
    ensure(url);
    const auto download = fixture.outputs.download(url->substr(std::string_view("https://server/files/").size()));
    ensure(download);
    CHECK(download->fileName == "scene.zip");
}

TEST_CASE("the uploaded files are for the owner, an admin and the owner of an accepting node") {
    Fixture fixture;
    const std::string hash = std::string(64, 'a');
    writeFile(fixture.folder / "blobs" / hash.substr(0, 2) / hash, "blend");
    ensure(fixture.database.execute("INSERT INTO blobs VALUES ('" + hash
                                    + "', 5, 1);"
                                      "INSERT INTO job_files VALUES (7, 'a.blend', '"
                                    + hash + "', 0), (7, 'tex/b.png', '" + hash + "', 0);"));
    CHECK(fixture.link("eve", "/sources") == "not-found");
    CHECK(fixture.link("ada", "/sources").starts_with("https://server/files/"));
    ensure(fixture.database.execute("INSERT INTO job_accepts VALUES (7, 2);"));
    const std::string url = fixture.link("eve", "/sources");
    ensure(url.starts_with("https://server/files/"));
    const auto download = fixture.outputs.download(url.substr(std::string_view("https://server/files/").size()));
    ensure(download);
    CHECK(download->fileName == "scene files.zip");
    int error = 0;
    zip_t* archive = zip_open(download->file.string().c_str(), ZIP_RDONLY, &error);
    ensure(archive != nullptr);
    CHECK(zip_get_num_entries(archive, 0) == 2);
    zip_stat_t stat;
    zip_stat_init(&stat);
    ensure(zip_stat(archive, "tex/b.png", 0, &stat) == 0);
    CHECK(stat.size == 5);
    zip_close(archive);
}

TEST_CASE("the partial file of an output is in a folder of its lease") {
    Fixture fixture;
    const auto first = fixture.outputs.uploadTarget(1, "job/7/a.png", 3);
    ensure(first);
    CHECK(*fixture.outputs.uploadTarget(1, "job/7/a.png", 3) == *first);
    CHECK(*first == fixture.folder / "output-parts/7/1000-1-0/a.png");
}
