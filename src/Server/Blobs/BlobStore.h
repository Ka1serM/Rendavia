#pragma once

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "RmlKit/Rpc/BlobServer.h"
#include "Server/Database/Database.h"
#include "Shared/Api.h"

namespace Rendavia::Server {

class OutputStore;
class Scheduler;

bool isBlobHash(std::string_view key);

//! Input blobs are keyed by their BLAKE2b-256 hex; a key under "job/" is an output of a node and goes to the OutputStore.
class BlobStore final {
public:
    static constexpr std::string_view outputPrefix = "job/";
    static constexpr std::chrono::hours unusedAge{24};

    BlobStore(Database& database, OutputStore& outputs, Scheduler& scheduler, std::filesystem::path dataFolder);

    std::expected<void, RmlKit::Core::Error> open(const std::filesystem::path& databasePath);
    void serve(RmlKit::Rpc::Server& server);

    std::filesystem::path blobPath(std::string_view hash) const;

    RmlKit::Rpc::Result<std::vector<std::string>> missingBlobs(const std::vector<std::string>& hashes);
    RmlKit::Rpc::Result<std::filesystem::path> uploadTarget(RmlKit::Rpc::Session& session, std::string_view key, std::int64_t size);
    RmlKit::Rpc::Result<void> commit(RmlKit::Rpc::Session& session, std::string_view key, const std::filesystem::path& file);
    RmlKit::Rpc::Result<std::filesystem::path> downloadSource(RmlKit::Rpc::Session& session, std::string_view key);
    RmlKit::Rpc::Result<void> removeUnused(std::filesystem::file_time_type before);

private:
    RmlKit::Rpc::Result<void> commitBlob(std::string_view hash, const std::filesystem::path& file);
    RmlKit::Rpc::Result<std::int64_t> uploadingNode(const RmlKit::Rpc::Session& session);
    RmlKit::Rpc::Result<void> removeUnusedRows(std::filesystem::file_time_type before);
    void removeStaleUploads(std::filesystem::file_time_type before);

    Database& database;
    OutputStore& outputs;
    Scheduler& scheduler;
    std::filesystem::path blobFolder;
    std::filesystem::path uploadFolder;
    std::mutex commitMutex;
    Database commitDatabase;
    std::optional<RmlKit::Rpc::BlobServer> transfers;
};

}
