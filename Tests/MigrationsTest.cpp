#include <string>

#include <doctest/doctest.h>
#include <sqlite3.h>

#include "Server/Database/Migrations.h"

TEST_CASE("every migration runs on an empty database") {
    sqlite3* database = nullptr;
    const int opened = sqlite3_open(":memory:", &database);
    CHECK(opened == SQLITE_OK);
    if (opened != SQLITE_OK)
        return;
    for (const std::string_view migration : Rendavia::Server::migrations()) {
        char* error = nullptr;
        const int result = sqlite3_exec(database, std::string(migration).c_str(), nullptr, nullptr, &error);
        CHECK_MESSAGE(result == SQLITE_OK, (error ? error : ""));
        sqlite3_free(error);
    }
    sqlite3_close(database);
}
