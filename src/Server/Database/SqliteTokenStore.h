#pragma once

#include "RmlKit/Rpc/Session.h"
#include "Server/Database/Database.h"

namespace Rendavia::Server {

//! A node session belongs to the node owner. A user or admin session needs the same role in the users row, at save and at find.
class SqliteTokenStore final : public RmlKit::Rpc::TokenStore {
public:
    explicit SqliteTokenStore(Database& database) : database(database) {}

    void save(std::string_view key, const RmlKit::Rpc::TokenOwner& owner, std::chrono::system_clock::time_point expires) override;
    std::optional<RmlKit::Rpc::TokenOwner> find(std::string_view key) override;
    void erase(std::string_view key) override;
    void eraseUser(std::string_view user) override;

private:
    template <typename... Values>
    std::expected<void, RmlKit::Core::Error> run(std::string_view sql, const Values&... values);

    Database& database;
};

}
