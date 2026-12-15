#include "Server/Database/Database.h"

#include <format>

#include <sqlite3.h>

#include "Server/Database/Migrations.h"

namespace Rendavia::Server {

namespace {
constexpr int busyTimeoutMilliseconds = 5000;
}

void Database::Close::operator()(sqlite3* handle) const {
    sqlite3_close_v2(handle);
}

std::expected<void, RmlKit::Core::Error> Database::open(const std::string& path) {
    sqlite3* opened = nullptr;
    const int code = sqlite3_open_v2(path.c_str(), &opened, SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE, nullptr);
    handle.reset(opened);
    if (code != SQLITE_OK) {
        auto failure = RmlKit::Core::fail("database", std::format("{}: {}", path, sqlite3_errstr(code)));
        handle.reset();
        return failure;
    }
    sqlite3_extended_result_codes(handle.get(), 1);
    sqlite3_busy_timeout(handle.get(), busyTimeoutMilliseconds);
    if (auto pragmas = execute("PRAGMA journal_mode = WAL; PRAGMA foreign_keys = ON;"); !pragmas)
        return pragmas;
    return migrate();
}

std::expected<Statement, RmlKit::Core::Error> Database::prepare(std::string_view sql) {
    sqlite3_stmt* prepared = nullptr;
    if (sqlite3_prepare_v2(handle.get(), sql.data(), static_cast<int>(sql.size()), &prepared, nullptr) != SQLITE_OK)
        return std::unexpected(error());
    return Statement(prepared);
}

std::expected<void, RmlKit::Core::Error> Database::execute(const std::string& sql) {
    if (sqlite3_exec(handle.get(), sql.c_str(), nullptr, nullptr, nullptr) != SQLITE_OK)
        return std::unexpected(error());
    return {};
}

std::int64_t Database::lastInsertId() const {
    return sqlite3_last_insert_rowid(handle.get());
}

std::int64_t Database::changes() const {
    return sqlite3_changes64(handle.get());
}

std::expected<void, RmlKit::Core::Error> Database::migrate() {
    const auto version = userVersion();
    if (!version)
        return std::unexpected(version.error());
    const auto steps = migrations();
    if (*version > static_cast<std::int64_t>(steps.size()))
        return RmlKit::Core::fail("database", std::format("The database has schema version {}, newer than this server ({}).", *version, steps.size()));
    for (auto index = static_cast<std::size_t>(*version); index < steps.size(); ++index) {
        const auto migrated = execute(std::format("BEGIN IMMEDIATE; {}\nPRAGMA user_version = {}; COMMIT;", steps[index], index + 1));
        if (migrated)
            continue;
        if (!sqlite3_get_autocommit(handle.get()))
            sqlite3_exec(handle.get(), "ROLLBACK", nullptr, nullptr, nullptr);
        return migrated;
    }
    return {};
}

std::expected<std::int64_t, RmlKit::Core::Error> Database::userVersion() {
    auto statement = prepare("PRAGMA user_version");
    if (!statement)
        return std::unexpected(statement.error());
    const auto row = statement->step();
    if (!row)
        return std::unexpected(row.error());
    return statement->integer(0);
}

RmlKit::Core::Error Database::error() const {
    return {.code = "database", .message = sqlite3_errmsg(handle.get())};
}

}
