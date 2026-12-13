#include "Hub/Blobs/BlobStore.h"

#include <algorithm>
#include <array>
#include <cstdio>
#include <utility>

#include <monocypher.h>

#include "Hub/Blobs/Sql.h"
#include "Hub/Output/OutputStore.h"
#include "RmlKit/Core/Utf8Path.h"

namespace Rendavia::Hub {

namespace {

using RmlKit::Core::fail;
using RmlKit::Rpc::Result;
using RmlKit::Rpc::Session;

constexpr std::size_t hashBytes = 32;
constexpr std::size_t readChunkBytes = 1 << 20;
constexpr std::int64_t cleanupIntervalSeconds = 3600;

bool isPerson(const Role role) {
    return role == Role::User || role == Role::Admin;
}

Result<std::string> hashFile(const std::filesystem::path& path) {
    const RmlKit::Rpc::BlobFile file = RmlKit::Rpc::openBlobFile(path, "rb");
    if (!file)
        return fail("blob-read", "The hub cannot read the uploaded file.");
    crypto_blake2b_ctx context;
    crypto_blake2b_init(&context, hashBytes);
    std::vector<std::uint8_t> buffer(readChunkBytes);
    while (const std::size_t read = std::fread(buffer.data(), 1, buffer.size(), file.get()))
        crypto_blake2b_update(&context, buffer.data(), read);
    if (std::ferror(file.get()))
        return fail("blob-read", "The hub cannot read the uploaded file.");
    std::array<std::uint8_t, hashBytes> hash{};
    crypto_blake2b_final(&context, hash.data());
    constexpr std::string_view digits = "0123456789abcdef";
    std::string text;
    text.reserve(hashBytes * 2);
    for (const std::uint8_t byte : hash) {
        text += digits[byte >> 4];
        text += digits[byte & 0xf];
    }
    return text;
}

}

bool isBlobHash(const std::string_view key) {
    return key.size() == hashBytes * 2 && std::ranges::all_of(key, [](const char digit) {
               return (digit >= '0' && digit <= '9') || (digit >= 'a' && digit <= 'f');
           });
}

BlobStore::BlobStore(Database& database, OutputStore& outputs, std::filesystem::path dataFolder)
    : database(database), outputs(outputs), blobFolder(dataFolder / "blobs"), uploadFolder(std::move(dataFolder) / "uploads") {}

std::expected<void, RmlKit::Core::Error> BlobStore::open(const std::filesystem::path& databasePath) {
    return commitDatabase.open(RmlKit::Core::utf8(databasePath));
}

void BlobStore::serve(RmlKit::Rpc::Server& server) {
    transfers.emplace(server, RmlKit::Rpc::BlobHooks{
                                  .upload =
                                      [this](Session& session, const std::string& key, const std::int64_t size) {
                                          return uploadTarget(session, key, size);
                                      },
                                  .commit =
                                      [this](Session& session, const std::string& key, const std::filesystem::path& file) {
                                          return commit(session, key, file);
                                      },
                                  .download =
                                      [this](Session& session, const std::string& key) {
                                          return downloadSource(session, key);
                                      },
                              });
    server.on<Rendavia::missingBlobs>([this](const RmlKit::Rpc::Authorized<Role::User, Role::Admin>&, std::vector<std::string> hashes) {
        return missingBlobs(hashes);
    });
    server.every(std::chrono::seconds(cleanupIntervalSeconds), [this] {
        if (auto removed = removeUnused(std::filesystem::file_time_type::clock::now() - unusedAge); !removed)
            std::fprintf(stderr, "Blobs: %s\n", removed.error().message.c_str());
    });
}

std::filesystem::path BlobStore::blobPath(const std::string_view hash) const {
    return blobFolder / hash.substr(0, 2) / hash;
}

Result<std::vector<std::string>> BlobStore::missingBlobs(const std::vector<std::string>& hashes) {
    if (!std::ranges::all_of(hashes, isBlobHash))
        return fail("bad-hash", "A blob hash is 64 lowercase hex digits.");
    auto statement = database.prepare("SELECT 1 FROM blobs WHERE hash = ?");
    if (!statement)
        return std::unexpected(statement.error());
    std::vector<std::string> missing;
    for (const std::string& hash : hashes) {
        if (auto bound = statement->bind(std::string_view(hash)); !bound)
            return std::unexpected(bound.error());
        const auto found = statement->step();
        if (!found)
            return std::unexpected(found.error());
        if (!*found)
            missing.push_back(hash);
    }
    return missing;
}

Result<std::filesystem::path> BlobStore::uploadTarget(Session& session, const std::string_view key, const std::int64_t size) {
    if (size < 0)
        return fail("bad-request", "A blob has no negative size.");
    if (key.starts_with(outputPrefix)) {
        const auto node = uploadingNode(session);
        if (!node)
            return std::unexpected(node.error());
        return outputs.uploadTarget(*node, key, size);
    }
    if (!isBlobHash(key))
        return fail("bad-hash", "A blob key is 64 lowercase hex digits or an output under job/.");
    const RmlKit::Rpc::TokenOwner owner = session.owner();
    if (owner.user.empty() || !isPerson(static_cast<Role>(owner.role)))
        return fail("unauthorized", "Log in as a user to upload files.");
    const std::filesystem::path folder = uploadFolder / owner.user;
    std::error_code error;
    std::filesystem::create_directories(folder, error);
    if (error)
        return fail("blob-write", "The hub cannot make its upload folder: " + error.message());
    return folder / key;
}

Result<void> BlobStore::commit(Session& session, const std::string_view key, const std::filesystem::path& file) {
    if (!key.starts_with(outputPrefix))
        return commitBlob(key, file);
    const auto node = uploadingNode(session);
    if (!node)
        return std::unexpected(node.error());
    return outputs.commit(*node, key, file);
}

Result<void> BlobStore::commitBlob(const std::string_view hash, const std::filesystem::path& file) {
    const auto actual = hashFile(file);
    if (!actual)
        return std::unexpected(actual.error());
    std::error_code error;
    if (*actual != hash) {
        std::filesystem::remove(file, error);
        return fail("bad-hash", "The uploaded bytes do not have the hash of their key.");
    }
    const std::int64_t size = static_cast<std::int64_t>(std::filesystem::file_size(file, error));
    if (error)
        return fail("blob-read", "The hub cannot read the uploaded file: " + error.message());
    const std::filesystem::path target = blobPath(hash);
    std::filesystem::create_directories(target.parent_path(), error);
    if (!error)
        std::filesystem::rename(file, target, error);
    if (error)
        return fail("blob-write", "The hub cannot store the blob: " + error.message());
    const std::scoped_lock lock(commitMutex);
    return Sql::run(commitDatabase, "INSERT INTO blobs (hash, size, refs) VALUES (?, ?, 0) ON CONFLICT (hash) DO NOTHING", hash, size);
}

Result<std::int64_t> BlobStore::uploadingNode(const Session& session) {
    const std::optional<std::int64_t> node = session.subject();
    if (session.role<Role>() != Role::Node || !node)
        return fail("unauthorized", "Only a node that signed its challenge uploads outputs.");
    return *node;
}

Result<std::filesystem::path> BlobStore::downloadSource(Session& session, const std::string_view key) {
    if (!isBlobHash(key))
        return fail("not-found", "A node downloads only input blobs.");
    const std::optional<std::int64_t> node = session.subject();
    const RmlKit::Rpc::TokenOwner owner = session.owner();
    if (static_cast<Role>(owner.role) != Role::Node || !node)
        return fail("unauthorized", "Only a node that signed its challenge downloads blobs.");
    const auto leased = Sql::exists(database,
                                    "SELECT 1 FROM tasks t JOIN nodes n ON n.id = t.node JOIN job_files f ON f.job = t.job "
                                    "WHERE t.node = ? AND t.status = ? AND n.owner = ? AND n.state = ? AND f.hash = ? LIMIT 1",
                                    *node, std::to_underlying(TaskStatus::Leased), std::string_view(owner.user), std::to_underlying(NodeState::Approved), key);
    if (!leased)
        return std::unexpected(leased.error());
    if (!*leased)
        return fail("unauthorized", "This node holds no task that needs the blob.");
    return blobPath(key);
}

Result<void> BlobStore::removeUnused(const std::filesystem::file_time_type before) {
    removeStaleUploads(before);
    return removeUnusedRows(before);
}

Result<void> BlobStore::removeUnusedRows(const std::filesystem::file_time_type before) {
    auto unused = database.prepare("SELECT hash FROM blobs WHERE refs = 0");
    if (!unused)
        return std::unexpected(unused.error());
    std::vector<std::string> old;
    while (true) {
        const auto row = unused->step();
        if (!row)
            return std::unexpected(row.error());
        if (!*row)
            break;
        std::error_code error;
        const std::string_view hash = unused->text(0);
        const auto written = std::filesystem::last_write_time(blobPath(hash), error);
        if (error || written < before)
            old.emplace_back(hash);
    }
    for (const std::string& hash : old) {
        if (auto erased = Sql::run(database, "DELETE FROM blobs WHERE hash = ? AND refs = 0", std::string_view(hash)); !erased)
            return erased;
        if (database.changes() == 0)
            continue;
        std::error_code ignored;
        std::filesystem::remove(blobPath(hash), ignored);
    }
    return {};
}

void BlobStore::removeStaleUploads(const std::filesystem::file_time_type before) {
    std::error_code error;
    for (auto entry = std::filesystem::recursive_directory_iterator(uploadFolder, error); !error && entry != std::filesystem::recursive_directory_iterator();
         entry.increment(error)) {
        std::error_code ignored;
        if (entry->is_regular_file(ignored) && entry->last_write_time(ignored) < before)
            std::filesystem::remove(entry->path(), ignored);
    }
}

}
