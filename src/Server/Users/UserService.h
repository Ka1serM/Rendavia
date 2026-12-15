#pragma once

#include <cstdint>
#include <filesystem>
#include <functional>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "RmlKit/Rpc/Method.h"
#include "Server/Database/Database.h"
#include "Server/Users/LoginLimiter.h"
#include "Shared/Api.h"

namespace RmlKit::Rpc {
class Server;
}

namespace Rendavia::Server {

//! Uses its own connection, because the password handlers run on worker threads next to the other handlers.
class UserService final {
public:
    static constexpr std::size_t minimumPasswordLength = 10;
    static constexpr std::size_t maximumPasswordLength = 256;

    using DeletedJobs = std::function<void(std::span<const std::int64_t> jobs)>;

    UserService();

    std::expected<void, RmlKit::Core::Error> open(const std::filesystem::path& databasePath);
    void serve(RmlKit::Rpc::Server& server, DeletedJobs deleted);

    RmlKit::Rpc::Result<std::string> createAdmin(std::string_view name);
    RmlKit::Rpc::Result<UserInfo> logIn(std::string_view name, std::string_view password, std::string_view address);
    RmlKit::Rpc::Result<void> changePassword(std::string_view name, std::string_view oldPassword, std::string_view newPassword, std::string_view address);
    RmlKit::Rpc::Result<UserInfo> me(std::string_view name);
    RmlKit::Rpc::Result<std::vector<UserInfo>> users();
    RmlKit::Rpc::Result<std::string> addUser(std::string_view name);
    RmlKit::Rpc::Result<std::string> resetPassword(std::string_view name);
    RmlKit::Rpc::Result<void> setDisabled(std::string_view admin, std::string_view name, bool disabled);
    RmlKit::Rpc::Result<std::vector<std::int64_t>> deleteUser(std::string_view admin, std::string_view name);

private:
    struct Stored {
        UserInfo info;
        std::string hash;
    };

    RmlKit::Rpc::Result<std::optional<Stored>> find(std::string_view name);
    RmlKit::Rpc::Result<std::string> insert(std::string_view name, Role role);
    RmlKit::Rpc::Result<void> storePassword(std::string_view name, std::string_view hash, bool mustChange);

    std::mutex mutex;
    Database database;
    LoginLimiter addressFailures;
    LoginLimiter nameFailures;
    const std::string unknownUserHash;
};

}
