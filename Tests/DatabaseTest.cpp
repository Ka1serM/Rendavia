#include <filesystem>
#include <optional>
#include <string>

#include <doctest/doctest.h>

#include "Hub/Database/Database.h"
#include "Hub/Database/Migrations.h"

using Rendavia::Hub::Database;

namespace {

std::int64_t pragmaInteger(Database& database, std::string_view sql) {
    auto statement = database.prepare(sql);
    if (!statement || !statement->step().value_or(false))
        return -1;
    return statement->integer(0);
}

std::filesystem::path freshFile() {
    const auto folder = std::filesystem::temp_directory_path() / "RendaviaDatabaseTest";
    std::filesystem::remove_all(folder);
    std::filesystem::create_directories(folder);
    return folder / "hub.sqlite";
}

}

TEST_CASE("open migrates a new file in WAL mode with foreign keys on") {
    const auto path = freshFile();
    {
        Database database;
        const auto opened = database.open(path.string());
        CHECK_MESSAGE(opened, (opened ? "" : opened.error().message));
        if (!opened)
            return;
        CHECK(pragmaInteger(database, "PRAGMA user_version") == static_cast<std::int64_t>(Rendavia::Hub::migrations().size()));
        CHECK(pragmaInteger(database, "PRAGMA foreign_keys") == 1);
        auto mode = database.prepare("PRAGMA journal_mode");
        CHECK(mode);
        if (!mode)
            return;
        CHECK(mode->step().value_or(false));
        CHECK(mode->text(0) == "wal");
        CHECK(database.execute("INSERT INTO users VALUES ('ada', 'hash', 0, 1, 0)"));
    }
    Database reopened;
    CHECK(reopened.open(path.string()));
    CHECK(pragmaInteger(reopened, "PRAGMA user_version") == static_cast<std::int64_t>(Rendavia::Hub::migrations().size()));
    CHECK(pragmaInteger(reopened, "SELECT count(*) FROM users") == 1);
    std::filesystem::remove_all(path.parent_path());
}

TEST_CASE("open refuses a database newer than the migrations") {
    const auto path = freshFile();
    {
        Database database;
        CHECK(database.open(path.string()));
        CHECK(database.execute("PRAGMA user_version = 1000"));
    }
    Database database;
    CHECK_FALSE(database.open(path.string()));
    std::filesystem::remove_all(path.parent_path());
}

TEST_CASE("statements bind, step and report failures") {
    Database database;
    CHECK(database.open(":memory:"));
    auto insert = database.prepare("INSERT INTO users VALUES (?, ?, ?, ?, ?)");
    CHECK(insert);
    if (!insert)
        return;
    CHECK(insert->bind(std::string_view("ada"), std::string_view("hash"), 1, 0, 0));
    CHECK(insert->run());
    CHECK(database.changes() == 1);
    CHECK(insert->bind(std::string_view("ada"), std::string_view("hash"), 1, 0, 0));
    CHECK_FALSE(insert->run());
    CHECK_FALSE(insert->bind(1, 2, 3, 4, 5, 6));

    auto job = database.prepare(
        "INSERT INTO jobs (owner, name, status, blend_path, image_digest, renderers, report, created) VALUES (?, 'j', 0, 'a.blend', 'd', 1, ?, 0)");
    CHECK(job);
    if (!job)
        return;
    CHECK(job->bind(std::string_view("nobody"), nullptr));
    CHECK_FALSE(job->run());
    CHECK(job->bind(std::string_view("ada"), std::optional<std::string_view>{}));
    CHECK(job->run());
    CHECK(database.lastInsertId() == 1);

    auto select = database.prepare("SELECT users.name, users.role, jobs.report FROM users JOIN jobs ON jobs.owner = users.name");
    CHECK(select);
    if (!select)
        return;
    CHECK(select->step().value_or(false));
    CHECK(select->text(0) == "ada");
    CHECK(select->integer(1) == 1);
    CHECK(select->isNull(2));
    CHECK_FALSE(select->step().value_or(true));
    CHECK_FALSE(database.prepare("SELECT FROM"));
}
