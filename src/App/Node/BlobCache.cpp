#include "App/Node/BlobCache.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <format>
#include <stop_token>
#include <system_error>
#include <utility>

#include <monocypher.h>

#include "RmlKit/Core/Utf8Path.h"
#include "RmlKit/Rpc/Blob.h"
#include "RmlKit/UI/Backend/Dispatcher.h"

namespace Rendavia::Node {

namespace {

using RmlKit::Core::fail;
using RmlKit::Core::utf8;
using RmlKit::Rpc::Result;
using RmlKit::UI::Dispatcher;

constexpr std::size_t hashBytes = 32;
constexpr std::string_view partSuffix = ".part";

struct CachedBlob {
    std::filesystem::file_time_type used;
    std::int64_t size = 0;
    std::filesystem::path path;
};

Result<void> fileFailure(std::string code, const std::filesystem::path& path, const std::error_code& error) {
    return fail(std::move(code), std::format("{}: {}", utf8(path), error.message()));
}

Result<void> verify(const std::filesystem::path& part, const std::filesystem::path& target, std::string_view hash, std::int64_t size) {
    const Result<std::string> actual = hashFile(part);
    if (!actual)
        return std::unexpected(actual.error());
    std::error_code error;
    const std::uintmax_t actualSize = std::filesystem::file_size(part, error);
    if (error)
        return fileFailure("blob-size", part, error);
    if (*actual != hash || static_cast<std::int64_t>(actualSize) != size) {
        std::filesystem::remove(part, error);
        return fail("blob-hash", std::format("The blob {} arrived with the wrong content.", hash));
    }
    if (std::filesystem::rename(part, target, error); error)
        return fileFailure("blob-store", target, error);
    return {};
}

bool isLowerHex(std::string_view text) {
    return std::ranges::all_of(text, [](char c) {
        return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f');
    });
}

bool isShardName(const std::filesystem::path& name) {
    const std::string text = name.string();
    return text.size() == 2 && isLowerHex(text);
}

Result<void> listShard(const std::filesystem::path& shard, std::vector<CachedBlob>& blobs, std::int64_t& total) {
    std::error_code error;
    for (auto entry = std::filesystem::directory_iterator(shard, error); !error && entry != std::filesystem::directory_iterator(); entry.increment(error)) {
        if (!entry->is_regular_file() || entry->path().filename().string().ends_with(partSuffix))
            continue;
        const std::int64_t size = static_cast<std::int64_t>(entry->file_size());
        total += size;
        blobs.push_back({entry->last_write_time(), size, entry->path()});
    }
    if (error)
        return fileFailure("cache-list", shard, error);
    return {};
}

Result<void> evict(const std::filesystem::path& folder, std::int64_t limitBytes, const std::vector<std::string>& kept) {
    std::vector<CachedBlob> blobs;
    std::int64_t total = 0;
    std::error_code error;
    for (auto entry = std::filesystem::directory_iterator(folder, error); !error && entry != std::filesystem::directory_iterator(); entry.increment(error)) {
        if (!entry->is_directory() || !isShardName(entry->path().filename()))
            continue;
        if (auto listed = listShard(entry->path(), blobs, total); !listed)
            return listed;
    }
    if (error)
        return fileFailure("cache-list", folder, error);
    if (total <= limitBytes)
        return {};
    std::ranges::sort(blobs, {}, &CachedBlob::used);
    for (const CachedBlob& blob : blobs) {
        if (total <= limitBytes)
            break;
        if (std::ranges::binary_search(kept, blob.path.filename().string()))
            continue;
        if (std::filesystem::remove(blob.path, error); error)
            return fileFailure("cache-evict", blob.path, error);
        total -= blob.size;
    }
    return {};
}

}

bool isBlobHash(std::string_view hash) {
    return hash.size() == hashBytes * 2 && isLowerHex(hash);
}

Result<std::string> hashFile(const std::filesystem::path& file) {
    const RmlKit::Rpc::BlobFile input = RmlKit::Rpc::openBlobFile(file, "rb");
    if (!input)
        return fail("blob-open", utf8(file) + " cannot be opened.");
    crypto_blake2b_ctx context;
    crypto_blake2b_init(&context, hashBytes);
    std::vector<std::uint8_t> buffer(1024 * 1024);
    for (std::size_t read = std::fread(buffer.data(), 1, buffer.size(), input.get()); read > 0; read = std::fread(buffer.data(), 1, buffer.size(), input.get()))
        crypto_blake2b_update(&context, buffer.data(), read);
    if (std::ferror(input.get()))
        return fail("blob-read", utf8(file) + " cannot be read.");
    std::array<std::uint8_t, hashBytes> hash{};
    crypto_blake2b_final(&context, hash.data());
    std::string text;
    text.reserve(hashBytes * 2);
    for (const std::uint8_t byte : hash)
        std::format_to(std::back_inserter(text), "{:02x}", byte);
    return text;
}

BlobCache::BlobCache(RmlKit::Rpc::Client& client, std::filesystem::path folder, std::int64_t limitBytes)
    : client(client), folder(std::move(folder)), limitBytes(limitBytes) {}

void BlobCache::fill(std::span<const FileEntry> files, Filled next) {
    filled = std::move(next);
    wanted.clear();
    missing.clear();
    std::error_code created;
    if (std::filesystem::create_directories(folder, created); created) {
        complete(fileFailure("cache-folder", folder, created));
        return;
    }
    for (const FileEntry& file : files) {
        if (!isBlobHash(file.hash)) {
            complete(fail("blob-hash", std::format("The file {} has the invalid hash {}.", file.path, file.hash)));
            return;
        }
        if (std::ranges::binary_search(wanted, file.hash))
            continue;
        wanted.insert(std::ranges::upper_bound(wanted, file.hash), file.hash);
        std::error_code error;
        const std::filesystem::path path = pathOf(file.hash);
        if (std::filesystem::exists(path, error)) {
            std::filesystem::last_write_time(path, std::filesystem::file_time_type::clock::now(), error);
            if (error) {
                complete(fileFailure("cache-touch", path, error));
                return;
            }
            continue;
        }
        missing.push_back({file.hash, file.size});
    }
    downloadNext();
}

void BlobCache::cancel() {
    download.reset();
    missing.clear();
    filled = {};
}

void BlobCache::downloadNext() {
    if (missing.empty()) {
        Dispatcher::run([weak = std::weak_ptr(self), folder = folder, limitBytes = limitBytes, kept = wanted](std::stop_token) {
            Dispatcher::postUi([weak, result = evict(folder, limitBytes, kept)]() mutable {
                if (const auto cache = weak.lock())
                    (*cache)->complete(std::move(result));
            });
        });
        return;
    }
    const std::filesystem::path target = pathOf(missing.back().hash);
    std::error_code error;
    if (std::filesystem::create_directories(target.parent_path(), error); error) {
        complete(fileFailure("cache-folder", target.parent_path(), error));
        return;
    }
    std::filesystem::path part = target;
    part += partSuffix;
    download = std::make_unique<RmlKit::Rpc::BlobDownload>(client, missing.back().hash, part, [weak = std::weak_ptr(self)](Result<void> result) mutable {
        Dispatcher::postUi([weak, result = std::move(result)]() mutable {
            if (const auto cache = weak.lock())
                (*cache)->downloaded(std::move(result));
        });
    });
}

void BlobCache::downloaded(Result<void> result) {
    download.reset();
    if (!filled)
        return;
    if (!result) {
        complete(std::move(result));
        return;
    }
    const std::filesystem::path target = pathOf(missing.back().hash);
    std::filesystem::path part = target;
    part += partSuffix;
    Dispatcher::run([weak = std::weak_ptr(self), part, target, blob = missing.back()](std::stop_token) {
        Dispatcher::postUi([weak, result = verify(part, target, blob.hash, blob.size)]() mutable {
            if (const auto cache = weak.lock())
                (*cache)->verified(std::move(result));
        });
    });
}

void BlobCache::verified(Result<void> result) {
    if (!filled)
        return;
    if (!result) {
        complete(std::move(result));
        return;
    }
    missing.pop_back();
    downloadNext();
}

void BlobCache::complete(Result<void> result) {
    if (!filled)
        return;
    Filled done = std::exchange(filled, {});
    missing.clear();
    done(std::move(result));
}

}
