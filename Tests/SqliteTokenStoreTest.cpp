#include <chrono>

#include <doctest/doctest.h>

#include "Server/Database/SqliteTokenStore.h"
#include "Shared/Roles.h"

using namespace std::chrono_literals;
using Rendavia::Server::Database;
using Rendavia::Server::SqliteTokenStore;
using RmlKit::Rpc::TokenOwner;

namespace {

constexpr std::int64_t admin = static_cast<std::int64_t>(Rendavia::Role::Admin);
constexpr std::int64_t user = static_cast<std::int64_t>(Rendavia::Role::User);
constexpr std::int64_t node = static_cast<std::int64_t>(Rendavia::Role::Node);
constexpr std::int64_t passwordChange = static_cast<std::int64_t>(Rendavia::Role::PasswordChange);

void addUsers(Database& database) {
    CHECK(database.open(":memory:"));
    CHECK(database.execute("INSERT INTO users VALUES ('ada', 'h', 1, 0, 0), ('bob', 'h', 0, 0, 0), ('eve', 'h', 0, 0, 1)"));
}

}

TEST_CASE("the token store keeps, finds and erases tokens") {
    Database database;
    addUsers(database);
    SqliteTokenStore store(database);
    const auto later = std::chrono::system_clock::now() + 1h;

    store.save("a1", {.user = "ada", .role = admin}, later);
    store.save("a2", {.user = "ada", .role = admin}, later);
    store.save("b1", {.user = "bob", .role = user}, later);
    const auto found = store.find("a1");
    CHECK(found);
    if (!found)
        return;
    CHECK(found->user == "ada");
    CHECK(found->role == admin);
    CHECK_FALSE(store.find("unknown"));

    store.erase("a1");
    CHECK_FALSE(store.find("a1"));
    CHECK(store.find("a2"));
    store.eraseUser("ada");
    CHECK_FALSE(store.find("a2"));
    CHECK(store.find("b1"));
}

TEST_CASE("the token store refuses expired tokens, wrong roles and disabled users") {
    Database database;
    addUsers(database);
    SqliteTokenStore store(database);
    const auto later = std::chrono::system_clock::now() + 1h;

    store.save("old", {.user = "bob", .role = user}, std::chrono::system_clock::now() - 1s);
    CHECK_FALSE(store.find("old"));
    store.save("raised", {.user = "bob", .role = admin}, later);
    CHECK_FALSE(store.find("raised"));
    store.save("unknown", {.user = "nobody", .role = user}, later);
    CHECK_FALSE(store.find("unknown"));
    store.save("disabled", {.user = "eve", .role = user}, later);
    CHECK_FALSE(store.find("disabled"));

    store.save("demoted", {.user = "ada", .role = admin}, later);
    CHECK(store.find("demoted"));
    CHECK(database.execute("UPDATE users SET role = 0 WHERE name = 'ada'"));
    CHECK_FALSE(store.find("demoted"));
}

TEST_CASE("a user who must change the password gets only a password change session") {
    Database database;
    addUsers(database);
    CHECK(database.execute("UPDATE users SET must_change = 1 WHERE name = 'bob'"));
    SqliteTokenStore store(database);
    const auto later = std::chrono::system_clock::now() + 1h;

    store.save("full", {.user = "bob", .role = user}, later);
    CHECK_FALSE(store.find("full"));
    store.save("change", {.user = "bob", .role = passwordChange}, later);
    CHECK(store.find("change"));
    CHECK(database.execute("UPDATE users SET must_change = 0 WHERE name = 'bob'"));
    CHECK_FALSE(store.find("change"));
    store.save("changeAgain", {.user = "bob", .role = passwordChange}, later);
    CHECK_FALSE(store.find("changeAgain"));
}

TEST_CASE("a node session keeps the node role for an enabled owner") {
    Database database;
    addUsers(database);
    SqliteTokenStore store(database);
    const auto later = std::chrono::system_clock::now() + 1h;

    store.save("n1", {.user = "bob", .role = node}, later);
    const auto found = store.find("n1");
    CHECK(found);
    if (!found)
        return;
    CHECK(found->user == "bob");
    CHECK(found->role == node);
    store.save("n2", {.user = "nobody", .role = node}, later);
    CHECK_FALSE(store.find("n2"));
    store.save("n3", {.user = "eve", .role = node}, later);
    CHECK_FALSE(store.find("n3"));
    CHECK(database.execute("UPDATE users SET disabled = 1 WHERE name = 'bob'"));
    CHECK_FALSE(store.find("n1"));
}
