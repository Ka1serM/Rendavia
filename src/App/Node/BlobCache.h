#pragma once

#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "RmlKit/Core/StdGaps.h"
#include "RmlKit/Rpc/BlobTransfer.h"
#include "RmlKit/Rpc/Client.h"
#include "RmlKit/Rpc/Method.h"
#include "Shared/Api.h"

namespace Rendavia::Node {

bool isBlobHash(std::string_view hash);
inline std::filesystem::path blobPath(const std::filesystem::path& folder, std::string_view hash) {
    return folder / hash.substr(0, 2) / hash;
}
RmlKit::Rpc::Result<std::string> hashFile(const std::filesystem::path& file);

class BlobCache final {
public:
    using Filled = std::move_only_function<void(RmlKit::Rpc::Result<void>)>;

    BlobCache(RmlKit::Rpc::Client& client, std::filesystem::path folder, std::int64_t limitBytes);
    BlobCache(const BlobCache&) = delete;
    BlobCache& operator=(const BlobCache&) = delete;

    const std::filesystem::path& getFolder() const { return folder; }
    std::filesystem::path pathOf(std::string_view hash) const { return blobPath(folder, hash); }
    void fill(std::span<const FileEntry> files, Filled filled);
    void cancel();

private:
    struct Missing {
        std::string hash;
        std::int64_t size = 0;
    };

    void downloadNext();
    void downloaded(RmlKit::Rpc::Result<void> result);
    void verified(RmlKit::Rpc::Result<void> result);
    void complete(RmlKit::Rpc::Result<void> result);

    RmlKit::Rpc::Client& client;
    std::filesystem::path folder;
    std::int64_t limitBytes = 0;
    std::vector<std::string> wanted;
    std::vector<Missing> missing;
    std::unique_ptr<RmlKit::Rpc::BlobDownload> download;
    Filled filled;
    std::shared_ptr<BlobCache*> self = std::make_shared<BlobCache*>(this);
};

}
