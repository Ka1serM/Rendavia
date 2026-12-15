#pragma once

#include <cstdint>
#include <expected>
#include <memory>
#include <string>
#include <string_view>

#include "RmlKit/Core/Error.h"
#include "Server/Database/Statement.h"

struct sqlite3;

namespace Rendavia::Server {

//! One SQLite connection. SQLite is built with SQLITE_THREADSAFE=2, so only one thread at a time may use it and its statements.
class Database final {
public:
    std::expected<void, RmlKit::Core::Error> open(const std::string& path);

    std::expected<Statement, RmlKit::Core::Error> prepare(std::string_view sql);
    std::expected<void, RmlKit::Core::Error> execute(const std::string& sql);
    std::int64_t lastInsertId() const;
    std::int64_t changes() const;

private:
    struct Close {
        void operator()(sqlite3* handle) const;
    };

    std::expected<void, RmlKit::Core::Error> migrate();
    std::expected<std::int64_t, RmlKit::Core::Error> userVersion();
    RmlKit::Core::Error error() const;

    std::unique_ptr<sqlite3, Close> handle;
};

}
