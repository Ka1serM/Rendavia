#include "Server/Users/UserService.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <format>
#include <utility>

#include "RmlKit/Rpc/Password.h"
#include "RmlKit/Rpc/Server.h"
#include "Server/Blobs/Sql.h"

using RmlKit::Core::fail;
using RmlKit::Rpc::Authorized;
using RmlKit::Rpc::LoggedIn;
using RmlKit::Rpc::Result;
using RmlKit::Rpc::Session;

namespace Rendavia::Server {

namespace {

constexpr std::uint32_t failuresPerAddress = 20;
constexpr std::uint32_t failuresPerName = 5;
constexpr auto failureWindow = std::chrono::minutes(15);
constexpr std::size_t maximumNameLength = 32;
constexpr std::size_t generatedPasswordLength = 20;

using AnyUser = Authorized<Role::User, Role::Admin, Role::PasswordChange>;
using Admin = Authorized<Role::Admin>;

bool isValidName(std::string_view name) {
    return !name.empty() && name.size() <= maximumNameLength && std::ranges::all_of(name, [](const char character) {
        return (character >= 'a' && character <= 'z') || (character >= 'A' && character <= 'Z') || (character >= '0' && character <= '9') || character == '.'
               || character == '_' || character == '-';
    });
}

std::unexpected<RmlKit::Core::Error> loginFailed() {
    return fail("login-failed", "The name or the password is wrong.");
}

std::unexpected<RmlKit::Core::Error> unknownUser() {
    return fail("unknown-user", "There is no such user.");
}

constexpr std::array<std::string_view, 9> deleteOwnedRows{
    "DELETE FROM sessions WHERE user = ?1",
    "DELETE FROM job_chosen WHERE user = ?1 OR job IN (SELECT id FROM jobs WHERE owner = ?1)",
    "DELETE FROM job_accepts WHERE node IN (SELECT id FROM nodes WHERE owner = ?1) OR job IN (SELECT id FROM jobs WHERE owner = ?1)",
    "DELETE FROM job_declines WHERE node IN (SELECT id FROM nodes WHERE owner = ?1) OR job IN (SELECT id FROM jobs WHERE owner = ?1)",
    "DELETE FROM tasks WHERE job IN (SELECT id FROM jobs WHERE owner = ?1)",
    "UPDATE blobs SET refs = refs - (SELECT COUNT(DISTINCT f.job) FROM job_files f JOIN jobs j ON j.id = f.job WHERE j.owner = ?1 AND f.hash = blobs.hash) "
    "WHERE hash IN (SELECT f.hash FROM job_files f JOIN jobs j ON j.id = f.job WHERE j.owner = ?1)",
    "DELETE FROM job_files WHERE job IN (SELECT id FROM jobs WHERE owner = ?1)",
    "DELETE FROM outputs WHERE job IN (SELECT id FROM jobs WHERE owner = ?1)",
    "DELETE FROM jobs WHERE owner = ?1",
};

//! A job that was for one of the deleted nodes goes to any node that may render it.
constexpr std::array<std::string_view, 3> deleteNodes{
    "UPDATE jobs SET node = NULL WHERE node IN (SELECT id FROM nodes WHERE owner = ?1)",
    "DELETE FROM node_capabilities WHERE node IN (SELECT id FROM nodes WHERE owner = ?1)",
    "DELETE FROM nodes WHERE owner = ?1",
};

std::string newPassword() {
    return RmlKit::Rpc::newToken().substr(0, generatedPasswordLength);
}

}

UserService::UserService()
    : addressFailures(failuresPerAddress, failureWindow), nameFailures(failuresPerName, failureWindow),
      unknownUserHash(RmlKit::Rpc::hashPassword(RmlKit::Rpc::newToken())) {}

std::expected<void, RmlKit::Core::Error> UserService::open(const std::filesystem::path& databasePath) {
    const std::scoped_lock lock(mutex);
    return database.open(databasePath.string());
}

void UserService::serve(RmlKit::Rpc::Server& server, DeletedJobs deleted) {
    server.onWorker<Rendavia::logIn>([this](Session& session, const std::string& name, const std::string& password) -> Result<void> {
        const auto account = logIn(name, password, session.address());
        if (!account)
            return std::unexpected(account.error());
        session.login(name, account->mustChange ? Role::PasswordChange : account->role);
        return {};
    });
    server.on<Rendavia::logOut>([](const LoggedIn& caller) {
        caller.session.logout();
    });
    server.onWorker<Rendavia::changePassword>(
        [this, &server](const AnyUser& caller, const std::string& oldPassword, const std::string& newPassword) -> Result<void> {
            if (auto changed = changePassword(caller.user, oldPassword, newPassword, caller.session.address()); !changed)
                return changed;
            server.logout(caller.user);
            return {};
        });
    server.on<Rendavia::me>([this](const AnyUser& caller) {
        return me(caller.user);
    });
    server.on<Rendavia::users>([this](const Admin&) {
        return users();
    });
    server.onWorker<Rendavia::addUser>([this](const Admin&, const std::string& name) {
        return addUser(name);
    });
    server.onWorker<Rendavia::resetPassword>([this, &server](const Admin&, const std::string& name) {
        auto password = resetPassword(name);
        if (password)
            server.logout(name);
        return password;
    });
    server.on<Rendavia::setDisabled>([this, &server](const Admin& caller, const std::string& name, const bool disabled) -> Result<void> {
        if (auto set = setDisabled(caller.user, name, disabled); !set)
            return set;
        if (disabled)
            server.logout(name);
        return {};
    });
    server.on<Rendavia::deleteUser>([this, &server, deleted = std::move(deleted)](const Admin& caller, const std::string& name) -> Result<void> {
        const auto jobs = deleteUser(caller.user, name);
        if (!jobs)
            return std::unexpected(jobs.error());
        server.logout(name);
        deleted(*jobs);
        return {};
    });
}

Result<std::string> UserService::createAdmin(std::string_view name) {
    return insert(name, Role::Admin);
}

Result<UserInfo> UserService::logIn(std::string_view name, std::string_view password, std::string_view address) {
    const auto now = LoginLimiter::Clock::now();
    std::optional<Stored> stored;
    {
        const std::scoped_lock lock(mutex);
        if (!addressFailures.allows(address, now) || !nameFailures.allows(name, now))
            return fail("too-many-attempts", "There were too many failed logins. Try again later.");
        auto found = find(name);
        if (!found)
            return std::unexpected(found.error());
        stored = std::move(*found);
    }
    const bool matches = RmlKit::Rpc::checkPassword(password, stored ? stored->hash : unknownUserHash);
    const std::scoped_lock lock(mutex);
    if (!matches || !stored || stored->info.disabled) {
        addressFailures.recordFailure(address, now);
        nameFailures.recordFailure(name, now);
        return loginFailed();
    }
    nameFailures.clear(name);
    return stored->info;
}

Result<void> UserService::changePassword(std::string_view name, std::string_view oldPassword, std::string_view newPassword, std::string_view address) {
    if (newPassword.size() < minimumPasswordLength || newPassword.size() > maximumPasswordLength)
        return fail("bad-password", std::format("A password has {} to {} characters.", minimumPasswordLength, maximumPasswordLength));
    if (newPassword == oldPassword)
        return fail("same-password", "The new password must be different from the old one.");
    if (auto account = logIn(name, oldPassword, address); !account)
        return std::unexpected(account.error());
    const std::string hash = RmlKit::Rpc::hashPassword(newPassword);
    const std::scoped_lock lock(mutex);
    return storePassword(name, hash, false);
}

Result<UserInfo> UserService::me(std::string_view name) {
    const std::scoped_lock lock(mutex);
    const auto found = find(name);
    if (!found)
        return std::unexpected(found.error());
    if (!*found)
        return unknownUser();
    return (*found)->info;
}

Result<std::vector<UserInfo>> UserService::users() {
    const std::scoped_lock lock(mutex);
    auto statement = database.prepare("SELECT name, role, disabled, must_change FROM users ORDER BY name");
    if (!statement)
        return std::unexpected(statement.error());
    std::vector<UserInfo> found;
    while (true) {
        const auto row = statement->step();
        if (!row)
            return std::unexpected(row.error());
        if (!*row)
            return found;
        found.push_back({.name = std::string(statement->text(0)),
                         .role = static_cast<Role>(statement->integer(1)),
                         .disabled = statement->integer(2) != 0,
                         .mustChange = statement->integer(3) != 0});
    }
}

Result<std::string> UserService::addUser(std::string_view name) {
    return insert(name, Role::User);
}

Result<std::string> UserService::resetPassword(std::string_view name) {
    std::string password = newPassword();
    const std::string hash = RmlKit::Rpc::hashPassword(password);
    const std::scoped_lock lock(mutex);
    if (auto stored = storePassword(name, hash, true); !stored)
        return std::unexpected(stored.error());
    return password;
}

Result<void> UserService::setDisabled(std::string_view admin, std::string_view name, const bool disabled) {
    if (disabled && admin == name)
        return fail("own-account", "An admin cannot disable the own account.");
    const std::scoped_lock lock(mutex);
    auto statement = database.prepare("UPDATE users SET disabled = ?1 WHERE name = ?2");
    if (!statement)
        return std::unexpected(statement.error());
    if (auto bound = statement->bind(disabled, name); !bound)
        return bound;
    if (auto ran = statement->run(); !ran)
        return ran;
    if (database.changes() == 0)
        return unknownUser();
    return {};
}

Result<std::vector<std::int64_t>> UserService::deleteUser(std::string_view admin, std::string_view name) {
    if (admin == name)
        return fail("own-account", "An admin cannot delete the own account.");
    const std::scoped_lock lock(mutex);
    Sql::Transaction transaction(database);
    if (auto begun = transaction.begin(); !begun)
        return std::unexpected(begun.error());
    auto owned = Sql::query(database, "SELECT id FROM jobs WHERE owner = ?1", name);
    if (!owned)
        return std::unexpected(owned.error());
    std::vector<std::int64_t> jobs;
    while (true) {
        const auto row = owned->step();
        if (!row)
            return std::unexpected(row.error());
        if (!*row)
            break;
        jobs.push_back(owned->integer(0));
    }
    for (const std::string_view sql : deleteOwnedRows)
        if (auto ran = Sql::run(database, sql, name); !ran)
            return std::unexpected(ran.error());
    if (auto requeued = Sql::run(database,
                                 "UPDATE tasks SET status = CASE WHEN status = ?2 THEN ?3 ELSE status END, node = NULL, lease_until = NULL "
                                 "WHERE node IN (SELECT id FROM nodes WHERE owner = ?1)",
                                 name, std::to_underlying(TaskStatus::Leased), std::to_underlying(TaskStatus::Queued));
        !requeued)
        return std::unexpected(requeued.error());
    for (const std::string_view sql : deleteNodes)
        if (auto ran = Sql::run(database, sql, name); !ran)
            return std::unexpected(ran.error());
    if (auto removed = Sql::run(database, "DELETE FROM users WHERE name = ?1", name); !removed)
        return std::unexpected(removed.error());
    if (database.changes() == 0)
        return unknownUser();
    if (auto committed = transaction.commit(); !committed)
        return std::unexpected(committed.error());
    return jobs;
}

Result<std::optional<UserService::Stored>> UserService::find(std::string_view name) {
    auto statement = database.prepare("SELECT hash, role, must_change, disabled FROM users WHERE name = ?1");
    if (!statement)
        return std::unexpected(statement.error());
    if (auto bound = statement->bind(name); !bound)
        return std::unexpected(bound.error());
    const auto row = statement->step();
    if (!row)
        return std::unexpected(row.error());
    if (!*row)
        return std::nullopt;
    return Stored{
        .info = {.name = std::string(name),
                 .role = static_cast<Role>(statement->integer(1)),
                 .disabled = statement->integer(3) != 0,
                 .mustChange = statement->integer(2) != 0},
        .hash = std::string(statement->text(0)),
    };
}

Result<std::string> UserService::insert(std::string_view name, const Role role) {
    if (!isValidName(name))
        return fail("bad-name", std::format("A name has 1 to {} letters, digits, dots, underscores or hyphens.", maximumNameLength));
    std::string password = newPassword();
    const std::string hash = RmlKit::Rpc::hashPassword(password);
    const std::scoped_lock lock(mutex);
    auto statement = database.prepare("INSERT INTO users (name, hash, role, must_change, disabled) VALUES (?1, ?2, ?3, 1, 0) ON CONFLICT (name) DO NOTHING");
    if (!statement)
        return std::unexpected(statement.error());
    if (auto bound = statement->bind(name, std::string_view(hash), static_cast<std::int64_t>(role)); !bound)
        return std::unexpected(bound.error());
    if (auto ran = statement->run(); !ran)
        return std::unexpected(ran.error());
    if (database.changes() == 0)
        return fail("name-taken", "This name is taken.");
    return password;
}

Result<void> UserService::storePassword(std::string_view name, std::string_view hash, const bool mustChange) {
    auto statement = database.prepare("UPDATE users SET hash = ?1, must_change = ?2 WHERE name = ?3");
    if (!statement)
        return std::unexpected(statement.error());
    if (auto bound = statement->bind(hash, mustChange, name); !bound)
        return bound;
    if (auto ran = statement->run(); !ran)
        return ran;
    if (database.changes() == 0)
        return unknownUser();
    return {};
}

}
