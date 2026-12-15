#include "Server/Database/Statement.h"

#include <sqlite3.h>

namespace Rendavia::Server {

void Statement::Finalize::operator()(sqlite3_stmt* handle) const {
    sqlite3_finalize(handle);
}

std::expected<bool, RmlKit::Core::Error> Statement::step() {
    const int code = sqlite3_step(handle.get());
    if (code == SQLITE_ROW)
        return true;
    if (code == SQLITE_DONE)
        return false;
    return RmlKit::Core::fail("database", sqlite3_errmsg(sqlite3_db_handle(handle.get())));
}

std::expected<void, RmlKit::Core::Error> Statement::run() {
    const auto row = step();
    if (!row)
        return std::unexpected(row.error());
    return {};
}

bool Statement::isNull(int column) const {
    return sqlite3_column_type(handle.get(), column) == SQLITE_NULL;
}

std::int64_t Statement::integer(int column) const {
    return sqlite3_column_int64(handle.get(), column);
}

std::string_view Statement::text(int column) const {
    const auto* text = reinterpret_cast<const char*>(sqlite3_column_text(handle.get(), column));
    if (!text)
        return {};
    return {text, static_cast<std::size_t>(sqlite3_column_bytes(handle.get(), column))};
}

void Statement::reset() {
    sqlite3_reset(handle.get());
    sqlite3_clear_bindings(handle.get());
}

std::expected<void, RmlKit::Core::Error> Statement::check(int code) const {
    if (code != SQLITE_OK)
        return RmlKit::Core::fail("database", sqlite3_errmsg(sqlite3_db_handle(handle.get())));
    return {};
}

std::expected<void, RmlKit::Core::Error> Statement::bindValue(int index, std::int64_t value) {
    return check(sqlite3_bind_int64(handle.get(), index, value));
}

std::expected<void, RmlKit::Core::Error> Statement::bindValue(int index, std::string_view value) {
    return check(sqlite3_bind_text64(handle.get(), index, value.data(), value.size(), SQLITE_TRANSIENT, SQLITE_UTF8));
}

std::expected<void, RmlKit::Core::Error> Statement::bindValue(int index, std::nullptr_t) {
    return check(sqlite3_bind_null(handle.get(), index));
}

}
