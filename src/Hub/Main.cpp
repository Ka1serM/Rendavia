#include <charconv>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <expected>
#include <filesystem>
#include <memory>
#include <span>
#include <string>
#include <string_view>

#include "Hub/Blobs/BlobStore.h"
#include "Hub/Blobs/JobService.h"
#include "Hub/Database/SqliteTokenStore.h"
#include "Hub/Inspect/Inspector.h"
#include "Hub/Output/OutputStore.h"
#include "Hub/Scheduler/Scheduler.h"
#include "Hub/Users/UserService.h"
#include "RmlKit/Rpc/Server.h"
#include "Shared/Api.h"

using namespace RmlKit::Rpc;
using namespace Rendavia::Hub;

namespace {

struct Config {
    std::string data;
    int port = 0;
    std::string origin;
    std::string web;
    std::string image;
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
        .web = environment("RENDAVIA_WEB", ""),
        .image = environment("RENDAVIA_IMAGE", ""),
        .downloadKeyFile = environment("RENDAVIA_DOWNLOAD_KEY_FILE", ""),
        .clientDownloadUrl = environment("RENDAVIA_CLIENT_DOWNLOAD_URL", ""),
    };
    const std::string port = environment("RENDAVIA_PORT", "9080");
    const auto [end, error] = std::from_chars(port.data(), port.data() + port.size(), config.port);
    if (error != std::errc{} || end != port.data() + port.size() || config.port <= 0 || config.port > 65535)
        return std::unexpected("RENDAVIA_PORT is not a port: " + port);
    const std::pair<const char*, const std::string*> required[] = {
        {"RENDAVIA_ORIGIN", &config.origin},
        {"RENDAVIA_WEB", &config.web},
        {"RENDAVIA_IMAGE", &config.image},
        {"RENDAVIA_DOWNLOAD_KEY_FILE", &config.downloadKeyFile},
        {"RENDAVIA_CLIENT_DOWNLOAD_URL", &config.clientDownloadUrl},
    };
    for (const auto& [name, value] : required)
        if (value->empty())
            return std::unexpected(std::string(name) + " is not set.");
    return config;
}

std::string databasePath(const std::string& data) {
    return data + "/hub.sqlite";
}

int createAdmin(std::string_view name) {
    UserService users;
    if (auto opened = users.open(databasePath(environment("RENDAVIA_DATA", "/srv/rendavia"))); !opened) {
        std::fprintf(stderr, "%s\n", opened.error().message.c_str());
        return 1;
    }
    const auto password = users.createAdmin(name);
    if (!password) {
        std::fprintf(stderr, "%s\n", password.error().message.c_str());
        return 1;
    }
    std::printf("%s\n", password->c_str());
    return 0;
}

}

int main(int argc, char** argv) {
    if (argc == 3 && std::string_view(argv[1]) == "create-admin")
        return createAdmin(argv[2]);
    if (argc != 1) {
        std::fprintf(stderr, "Usage: RendaviaHub [create-admin <name>]\n");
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
        .webFolder = config->web,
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
    Inspector inspector(path, config->data, [&](const std::int64_t jobId) {
        server.post([&scheduler, jobId] {
            scheduler.announceJob(jobId);
            scheduler.announceOffers();
        });
    });
    if (auto started = inspector.start(); !started) {
        std::fprintf(stderr, "%s\n", started.error().message.c_str());
        return 1;
    }
    BlobStore blobs(database, outputs, config->data);
    if (auto blobsOpened = blobs.open(path); !blobsOpened) {
        std::fprintf(stderr, "%s\n", blobsOpened.error().message.c_str());
        return 1;
    }
    blobs.serve(server);
    JobService jobs(database, scheduler, inspector, config->image, [] {
        return std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count();
    });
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
        return Rendavia::Hello{.protocolVersion = Rendavia::protocolVersion, .downloadUrl = config->clientDownloadUrl, .image = config->image};
    });

    return server.run();
}
