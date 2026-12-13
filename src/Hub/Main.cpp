#include <charconv>
#include <cstdio>
#include <cstdlib>
#include <expected>
#include <string>

#include "RmlKit/Rpc/Server.h"
#include "Shared/Api.h"

using namespace RmlKit::Rpc;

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

}

int main() {
    const auto config = readConfig();
    if (!config) {
        std::fprintf(stderr, "%s\n", config.error().c_str());
        return 1;
    }
    Server server({.port = config->port, .origins = {config->origin}});

    server.on<Rendavia::hello>([&](std::int32_t) {
        return Rendavia::Hello{.protocolVersion = Rendavia::protocolVersion, .downloadUrl = config->clientDownloadUrl};
    });

    return server.run();
}
