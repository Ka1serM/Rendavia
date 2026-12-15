#include "Server/Database/SqliteTokenStore.h"

#include <cstdio>

#include "Shared/Roles.h"

namespace Rendavia::Server {

namespace {

constexpr std::int64_t nodeRole = static_cast<std::int64_t>(Role::Node);
constexpr std::int64_t passwordChangeRole = static_cast<std::int64_t>(Role::PasswordChange);

std::int64_t unixSeconds(std::chrono::system_clock::time_point time) {
    return std::chrono::duration_cast<std::chrono::seconds>(time.time_since_epoch()).count();
}

void report(const RmlKit::Core::Error& error) {
    std::fprintf(stderr, "Token store: %s\n", error.message.c_str());
}

}

template <typename... Values>
std::expected<void, RmlKit::Core::Error> SqliteTokenStore::run(std::string_view sql, const Values&... values) {
    auto statement = database.prepare(sql);
    if (!statement)
        return std::unexpected(statement.error());
    if (auto bound = statement->bind(values...); !bound)
        return bound;
    return statement->run();
}

void SqliteTokenStore::save(std::string_view key, const RmlKit::Rpc::TokenOwner& owner, std::chrono::system_clock::time_point expires) {
    const std::int64_t now = unixSeconds(std::chrono::system_clock::now());
    if (auto purged = run("DELETE FROM sessions WHERE expires <= ?", now); !purged)
        return report(purged.error());
    auto saved = run("INSERT OR REPLACE INTO sessions (key, user, role, expires) SELECT ?1, name, ?2, ?3 FROM users WHERE name = ?4 AND disabled = 0 AND "
                     "(?2 = ?5 OR (?2 = ?6 AND must_change = 1) OR (?2 = role AND must_change = 0))",
                     key, owner.role, unixSeconds(expires), std::string_view(owner.user), nodeRole, passwordChangeRole);
    if (!saved)
        return report(saved.error());
    if (database.changes() == 0)
        report({.code = "database", .message = "no enabled user " + owner.user + " with role " + std::to_string(owner.role)});
}

std::optional<RmlKit::Rpc::TokenOwner> SqliteTokenStore::find(std::string_view key) {
    auto statement =
        database.prepare("SELECT users.name, sessions.role FROM sessions JOIN users ON users.name = sessions.user WHERE sessions.key = ?1 AND "
                         "sessions.expires > ?2 AND users.disabled = 0 AND (sessions.role = ?3 OR (sessions.role = ?4 AND users.must_change = 1) OR "
                         "(sessions.role = users.role AND users.must_change = 0))");
    if (!statement) {
        report(statement.error());
        return std::nullopt;
    }
    if (auto bound = statement->bind(key, unixSeconds(std::chrono::system_clock::now()), nodeRole, passwordChangeRole); !bound) {
        report(bound.error());
        return std::nullopt;
    }
    const auto row = statement->step();
    if (!row)
        report(row.error());
    if (!row || !*row)
        return std::nullopt;
    return RmlKit::Rpc::TokenOwner{.user = std::string(statement->text(0)), .role = statement->integer(1)};
}

void SqliteTokenStore::erase(std::string_view key) {
    if (auto erased = run("DELETE FROM sessions WHERE key = ?", key); !erased)
        report(erased.error());
}

void SqliteTokenStore::eraseUser(std::string_view user) {
    if (auto erased = run("DELETE FROM sessions WHERE user = ?", user); !erased)
        report(erased.error());
}

}
