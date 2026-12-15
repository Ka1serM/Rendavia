#include <chrono>
#include <filesystem>
#include <string>

#include <doctest/doctest.h>

#include "Server/Users/LoginLimiter.h"
#include "Server/Users/UserService.h"

using namespace std::chrono_literals;
using Rendavia::Role;
using Rendavia::Server::LoginLimiter;
using Rendavia::Server::UserService;

namespace {

std::filesystem::path freshFile() {
    const auto folder = std::filesystem::temp_directory_path() / "RendaviaUserServiceTest";
    std::filesystem::remove_all(folder);
    std::filesystem::create_directories(folder);
    return folder / "db.sqlite";
}

template <typename Value>
std::string codeOf(const RmlKit::Rpc::Result<Value>& result) {
    return result ? std::string() : result.error().code;
}

}

TEST_CASE("the login limiter blocks a key after the limit until the window ends") {
    LoginLimiter limiter(2, 10min);
    const auto start = LoginLimiter::Clock::now();
    CHECK(limiter.allows("ann", start));
    limiter.recordFailure("ann", start);
    limiter.recordFailure("ann", start + 1min);
    CHECK_FALSE(limiter.allows("ann", start + 2min));
    CHECK(limiter.allows("bob", start + 2min));
    CHECK(limiter.allows("ann", start + 10min));
    limiter.recordFailure("ann", start + 11min);
    CHECK(limiter.allows("ann", start + 11min));
    limiter.recordFailure("ann", start + 11min);
    CHECK_FALSE(limiter.allows("ann", start + 11min));
    limiter.clear("ann");
    CHECK(limiter.allows("ann", start + 11min));
}

TEST_CASE("a new admin must change the password before admin work") {
    UserService service;
    const auto opened = service.open(freshFile());
    CHECK(opened);
    if (!opened)
        return;
    const auto password = service.createAdmin("root");
    CHECK(password);
    if (!(password))
        return;
    CHECK(codeOf(service.createAdmin("root")) == "name-taken");

    const auto first = service.logIn("root", *password, "1.1.1.1");
    CHECK(first);
    if (!(first))
        return;
    CHECK(first->role == Role::Admin);
    CHECK(first->mustChange);

    CHECK(codeOf(service.changePassword("root", "wrong", "a long new password", "1.1.1.1")) == "login-failed");
    CHECK(codeOf(service.changePassword("root", *password, "short", "1.1.1.1")) == "bad-password");
    CHECK(codeOf(service.changePassword("root", *password, *password, "1.1.1.1")) == "same-password");
    CHECK(service.changePassword("root", *password, "a long new password", "1.1.1.1"));

    CHECK(codeOf(service.logIn("root", *password, "1.1.1.1")) == "login-failed");
    const auto second = service.logIn("root", "a long new password", "1.1.1.1");
    CHECK(second);
    if (!(second))
        return;
    CHECK_FALSE(second->mustChange);
    CHECK(service.me("root")->role == Role::Admin);
}

TEST_CASE("the admin adds, resets and disables users") {
    UserService service;
    const auto opened = service.open(freshFile());
    CHECK(opened);
    if (!opened)
        return;
    CHECK(codeOf(service.addUser("")) == "bad-name");
    CHECK(codeOf(service.addUser("a b")) == "bad-name");
    CHECK(codeOf(service.addUser(std::string(33, 'a'))) == "bad-name");
    const auto added = service.addUser("ann.b-c_1");
    CHECK(added);
    if (!(added))
        return;
    CHECK(added->size() == 20);
    CHECK(codeOf(service.addUser("ann.b-c_1")) == "name-taken");
    const auto adminAdded = service.createAdmin("root");
    CHECK(adminAdded);
    if (!adminAdded)
        return;

    const auto users = service.users();
    CHECK(users);
    if (!(users))
        return;
    CHECK(users->size() == 2);
    if (!(users->size() == 2))
        return;
    CHECK((*users)[0].name == "ann.b-c_1");
    CHECK((*users)[0].role == Role::User);
    CHECK((*users)[1].role == Role::Admin);

    const auto changed = service.changePassword("ann.b-c_1", *added, "ann's new password", "2.2.2.2");
    CHECK(changed);
    if (!changed)
        return;
    const auto reset = service.resetPassword("ann.b-c_1");
    CHECK(reset);
    if (!(reset))
        return;
    const auto afterReset = service.logIn("ann.b-c_1", *reset, "2.2.2.2");
    CHECK(afterReset);
    if (!(afterReset))
        return;
    CHECK(afterReset->mustChange);
    CHECK(codeOf(service.resetPassword("nobody")) == "unknown-user");

    CHECK(codeOf(service.setDisabled("root", "root", true)) == "own-account");
    CHECK(codeOf(service.setDisabled("root", "nobody", true)) == "unknown-user");
    const auto disabled = service.setDisabled("root", "ann.b-c_1", true);
    CHECK(disabled);
    if (!disabled)
        return;
    CHECK(service.me("ann.b-c_1")->disabled);
    CHECK(codeOf(service.logIn("ann.b-c_1", *reset, "2.2.2.2")) == "login-failed");
    const auto enabled = service.setDisabled("root", "ann.b-c_1", false);
    CHECK(enabled);
    if (!enabled)
        return;
    CHECK(service.logIn("ann.b-c_1", *reset, "2.2.2.2"));
}

TEST_CASE("a failed login gives one error and the limits per name and per address hold") {
    UserService service;
    const auto opened = service.open(freshFile());
    CHECK(opened);
    if (!opened)
        return;
    const auto password = service.addUser("ann");
    CHECK(password);
    if (!(password))
        return;
    CHECK(codeOf(service.logIn("nobody", "x", "3.3.3.3")) == "login-failed");
    CHECK(service.logIn("nobody", "x", "3.3.3.3").error().message == service.logIn("ann", "x", "3.3.3.4").error().message);

    for (int attempt = 0; attempt < 4; ++attempt)
        CHECK(codeOf(service.logIn("ann", "wrong", "4.4.4." + std::to_string(attempt))) == "login-failed");
    CHECK(codeOf(service.logIn("ann", *password, "5.5.5.5")) == "too-many-attempts");

    for (int attempt = 0; attempt < 18; ++attempt)
        CHECK(codeOf(service.logIn("guess" + std::to_string(attempt), "x", "3.3.3.3")) == "login-failed");
    CHECK(codeOf(service.logIn("someone", "x", "3.3.3.3")) == "too-many-attempts");
    CHECK(codeOf(service.logIn("someone", "x", "6.6.6.6")) == "login-failed");
}
