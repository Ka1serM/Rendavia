#include <charconv>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <expected>
#include <filesystem>
#include <iostream>
#include <memory>
#include <span>
#include <string>
#include <string_view>

#include <unistd.h>

#include "RmlKit/Rpc/Server.h"
#include "Server/Blobs/BlobStore.h"
#include "Server/Blobs/JobService.h"
#include "Server/Database/SqliteTokenStore.h"
#include "Server/Inspect/Inspector.h"
#include "Server/Output/OutputStore.h"
#include "Server/Scheduler/Scheduler.h"
#include "Server/Users/UserService.h"
#include "Shared/Api.h"

using namespace RmlKit::Rpc;
using namespace Rendavia::Server;

namespace {

struct Config {
    std::string data;
    int port = 0;
    std::string origin;
    std::string downloadKeyFile;
    std::string clientDownloadUrl;
};

std::string environment(const char* name, const char* standard) {
    const char* value = std::getenv(name);
    return value ? value : standard;
}

std::expected<Config, std::string> readConfig() {
    Config config{
        .data = environment("RENDAVIA_DATA", "/srv/rendavia"),
        .origin = environment("RENDAVIA_ORIGIN", ""),
        .downloadKeyFile = environment("RENDAVIA_DOWNLOAD_KEY_FILE", ""),
        .clientDownloadUrl = environment("RENDAVIA_CLIENT_DOWNLOAD_URL", ""),
    };
    const std::string port = environment("RENDAVIA_PORT", "9080");
    const auto [end, error] = std::from_chars(port.data(), port.data() + port.size(), config.port);
    if (error != std::errc{} || end != port.data() + port.size() || config.port <= 0 || config.port > 65535)
        return std::unexpected("RENDAVIA_PORT is not a port: " + port);
    const std::pair<const char*, const std::string*> required[] = {
        {"RENDAVIA_ORIGIN", &config.origin},
        {"RENDAVIA_DOWNLOAD_KEY_FILE", &config.downloadKeyFile},
        {"RENDAVIA_CLIENT_DOWNLOAD_URL", &config.clientDownloadUrl},
    };
    for (const auto& [name, value] : required)
        if (value->empty())
            return std::unexpected(std::string(name) + " is not set.");
    return config;
}

std::string databasePath(const std::string& data) {
    return data + "/db.sqlite";
}

//! create-admin makes a new admin; set-password gives an existing account a new password.
int setUpAccount(std::string_view command, std::string_view name) {
    UserService users;
    if (auto opened = users.open(databasePath(environment("RENDAVIA_DATA", "/srv/rendavia"))); !opened) {
        std::fprintf(stderr, "%s\n", opened.error().message.c_str());
        return 1;
    }
    //! A piped line becomes the password, so it is in no argument list and no output; a terminal gets a password that must change at the first login.
    const bool piped = !isatty(STDIN_FILENO);
    std::string chosen;
    if (piped) {
        std::getline(std::cin, chosen);
        if (chosen.size() < UserService::minimumPasswordLength || chosen.size() > UserService::maximumPasswordLength) {
            std::fprintf(stderr, "A password has %zu to %zu characters.\n", UserService::minimumPasswordLength, UserService::maximumPasswordLength);
            return 1;
        }
    }
    const auto password = command == "create-admin" ? users.createAdmin(name) : users.resetPassword(name);
    if (!password) {
        std::fprintf(stderr, "%s\n", password.error().message.c_str());
        return 1;
    }
    if (!piped) {
        std::printf("%s\n", password->c_str());
        return 0;
    }
    if (auto changed = users.changePassword(name, *password, chosen, command); !changed) {
        std::fprintf(stderr, "%s\n", changed.error().message.c_str());
        return 1;
    }
    return 0;
}

}

int main(int argc, char** argv) {
    if (argc == 3 && (std::string_view(argv[1]) == "create-admin" || std::string_view(argv[1]) == "set-password"))
        return setUpAccount(argv[1], argv[2]);
    if (argc != 1) {
        std::fprintf(stderr, "Usage: rendavia-server [create-admin <name> | set-password <name>]\n");
        return 1;
    }
    const auto config = readConfig();
    if (!config) {
        std::fprintf(stderr, "%s\n", config.error().c_str());
        return 1;
    }
    Database database;
    UserService users;
    const std::string path = databasePath(config->data);
    auto opened = database.open(path);
    if (opened)
        opened = users.open(path);
    if (!opened) {
        std::fprintf(stderr, "%s\n", opened.error().message.c_str());
        return 1;
    }
    Server server({
        .port = config->port,
        .origins = {config->origin},
        .sessions = std::make_shared<SqliteTokenStore>(database),
        .addressHeader = "CF-Connecting-IP",
    });
    Scheduler scheduler(database, server, [] {
        return std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count();
    });
    scheduler.serve();
    OutputStore outputs(server, scheduler, config->data, config->origin, [] {
        return std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count();
    });
    if (auto served = outputs.open(path, config->downloadKeyFile).and_then([&] {
            return outputs.serve();
        });
        !served) {
        std::fprintf(stderr, "%s\n", served.error().message.c_str());
        return 1;
    }
    BlobStore blobs(database, outputs, scheduler, config->data);
    if (auto blobsOpened = blobs.open(path); !blobsOpened) {
        std::fprintf(stderr, "%s\n", blobsOpened.error().message.c_str());
        return 1;
    }
    blobs.serve(server);
    JobService jobs(database, scheduler, [] {
        return std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count();
    });
    jobs.onFilesChanged([&](const std::int64_t job) {
        if (auto linked = outputs.linkFiles(job); !linked)
            std::fprintf(stderr, "Files: %s\n", linked.error().message.c_str());
    });
    Inspector inspector(server, scheduler, config->data);
    jobs.onInspecting([&](const std::int64_t job) {
        inspector.inspect(job);
    });
    inspector.inspectWaiting();
    jobs.serve(server);
    users.serve(server, [&](const std::span<const std::int64_t> deletedJobs) {
        for (const std::int64_t job : deletedJobs)
            if (auto removed = outputs.removeJob(job); !removed)
                std::fprintf(stderr, "Outputs: %s\n", removed.error().message.c_str());
        if (auto removed = blobs.removeUnused(std::filesystem::file_time_type::clock::now() - BlobStore::unusedAge); !removed)
            std::fprintf(stderr, "Blobs: %s\n", removed.error().message.c_str());
        scheduler.announceNodes();
        scheduler.announceOffers();
    });

    server.on<Rendavia::hello>([&](std::int32_t) {
        return Rendavia::Hello{.protocolVersion = Rendavia::protocolVersion, .downloadUrl = config->clientDownloadUrl};
    });

    return server.run();
}
