#include <map>
#include <memory>

#include <doctest/doctest.h>

#include "RmlKit/Rpc/Server.h"
#include "Shared/Roles.h"

using Rendavia::Role;
using namespace RmlKit::Rpc;

TEST_CASE("a handler for a role refuses the other roles") {
    Server server;
    Session session(server, {});
    CHECK(authorize<Authorized<Role::Admin>>(session).error().code == "unauthorized");
    CHECK(authorize<LoggedIn>(session).error().code == "unauthorized");

    session.login("ann", Role::User);
    CHECK(authorize<LoggedIn>(session)->user == "ann");
    CHECK(authorize<Authorized<Role::User>>(session)->role == Role::User);
    CHECK(authorize<Authorized<Role::Admin>>(session).error().code == "unauthorized");
    CHECK(authorize<Authorized<Role::Admin, Role::Node>>(session).error().code == "unauthorized");

    session.login("bob", Role::Admin);
    CHECK(authorize<Authorized<Role::Admin>>(session)->user == "bob");
    CHECK(authorize<Authorized<Role::Admin, Role::Node>>(session).has_value());
    CHECK(session.role<Role>() == Role::Admin);

    session.logout();
    CHECK(authorize<Authorized<Role::Admin>>(session).error().code == "unauthorized");
}

namespace {
class Store final : public TokenStore {
public:
    void save(const std::string_view key, const TokenOwner& owner, std::chrono::system_clock::time_point) override { owners[std::string(key)] = owner; }
    std::optional<TokenOwner> find(const std::string_view key) override {
        const auto found = owners.find(std::string(key));
        return found == owners.end() ? std::nullopt : std::optional(found->second);
    }
    void erase(const std::string_view key) override { owners.erase(std::string(key)); }
    void eraseUser(std::string_view) override {}
    std::map<std::string, TokenOwner, std::less<>> owners;
};
}

TEST_CASE("the token store keeps the role with the token") {
    const auto store = std::make_shared<Store>();
    Server server({.sessions = store});
    Session session(server, {});
    session.login("bob", Role::Admin);
    CHECK(store->owners.size() == 1);
    if (store->owners.empty())
        return;
    CHECK(store->owners.begin()->second.user == "bob");
    CHECK(store->owners.begin()->second.role == static_cast<std::int64_t>(Role::Admin));
}
