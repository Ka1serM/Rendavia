#pragma once

#include <string_view>

#include "RmlKit/Rpc/Method.h"
#include "Server/Database/Database.h"

namespace Rendavia::Server::Sql {

template <typename... Values>
RmlKit::Rpc::Result<Statement> query(Database& database, const std::string_view sql, const Values&... values) {
    auto statement = database.prepare(sql);
    if (!statement)
        return statement;
    if (auto bound = statement->bind(values...); !bound)
        return std::unexpected(bound.error());
    return statement;
}

template <typename... Values>
RmlKit::Rpc::Result<void> run(Database& database, const std::string_view sql, const Values&... values) {
    return query(database, sql, values...).and_then([](Statement statement) {
        return statement.run();
    });
}

template <typename... Values>
RmlKit::Rpc::Result<bool> exists(Database& database, const std::string_view sql, const Values&... values) {
    return query(database, sql, values...).and_then([](Statement statement) {
        return statement.step();
    });
}

class Transaction final {
public:
    explicit Transaction(Database& database) : database(database) {}
    ~Transaction() {
        if (open)
            static_cast<void>(database.execute("ROLLBACK"));
    }
    Transaction(const Transaction&) = delete;
    Transaction& operator=(const Transaction&) = delete;

    RmlKit::Rpc::Result<void> begin() {
        auto begun = database.execute("BEGIN IMMEDIATE");
        open = begun.has_value();
        return begun;
    }

    RmlKit::Rpc::Result<void> commit() {
        auto committed = database.execute("COMMIT");
        open = !committed.has_value();
        return committed;
    }

private:
    Database& database;
    bool open = false;
};

}
