#pragma once

#include <concepts>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <memory>
#include <optional>
#include <string_view>

#include "RmlKit/Core/Error.h"

struct sqlite3_stmt;

namespace Rendavia::Server {

class Database;

class Statement final {
public:
    template <typename... Values>
    std::expected<void, RmlKit::Core::Error> bind(const Values&... values) {
        reset();
        int index = 0;
        std::expected<void, RmlKit::Core::Error> result;
        static_cast<void>((... && (result = bindValue(++index, values)).has_value()));
        return result;
    }

    //! True when a row is ready, false when the statement is done.
    std::expected<bool, RmlKit::Core::Error> step();
    std::expected<void, RmlKit::Core::Error> run();

    bool isNull(int column) const;
    std::int64_t integer(int column) const;
    //! SQLite keeps the text only until the next step, bind or the end of the statement.
    std::string_view text(int column) const;

private:
    friend class Database;

    struct Finalize {
        void operator()(sqlite3_stmt* handle) const;
    };

    explicit Statement(sqlite3_stmt* handle) : handle(handle) {}

    void reset();
    std::expected<void, RmlKit::Core::Error> check(int code) const;
    std::expected<void, RmlKit::Core::Error> bindValue(int index, std::int64_t value);
    std::expected<void, RmlKit::Core::Error> bindValue(int index, std::string_view value);
    std::expected<void, RmlKit::Core::Error> bindValue(int index, std::nullptr_t);

    template <std::integral Value>
    std::expected<void, RmlKit::Core::Error> bindValue(int index, Value value) {
        return bindValue(index, static_cast<std::int64_t>(value));
    }

    template <typename Value>
    std::expected<void, RmlKit::Core::Error> bindValue(int index, const std::optional<Value>& value) {
        if (!value)
            return bindValue(index, nullptr);
        return bindValue(index, *value);
    }

    std::unique_ptr<sqlite3_stmt, Finalize> handle;
};

}
