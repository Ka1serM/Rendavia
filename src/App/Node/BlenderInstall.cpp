#include "App/Node/BlenderInstall.h"

#include <array>
#include <charconv>
#include <cstdio>
#include <format>
#include <memory>
#include <system_error>
#include <utility>
#include <vector>

#include <ixwebsocket/IXHttpClient.h>
#include <ixwebsocket/IXNetSystem.h>
#include <mbedtls/sha256.h>
#include <zip.h>

#if !PLATFORM_WINDOWS
#include <reproc++/drain.hpp>
#include <reproc++/reproc.hpp>
#endif

#include "App/Node/Workspace.h"
#include "RmlKit/Core/Utf8Path.h"
#include "RmlKit/Rpc/Blob.h"
#include "RmlKit/Rpc/SystemTls.h"

namespace Rendavia::Node {

namespace {

using RmlKit::Core::fail;
using RmlKit::Core::utf8;
using RmlKit::Rpc::Result;

struct PinnedFile {
    std::string_view name;
    std::string_view url;
    std::string_view sha256;
};

constexpr std::string_view blenderSeries = "5.3";
#if PLATFORM_WINDOWS
constexpr PinnedFile blenderArchive{"Blender 5.3.1", "https://download.blender.org/release/Blender5.3/blender-5.3.1-windows-x64.zip",
                                    "7545c1e6e505297e8ba63d2cd6939daeba6c90c91946a8f6b7ef741e334b8005"};
constexpr std::string_view blenderProgram = "blender.exe";
#else
constexpr PinnedFile blenderArchive{"Blender 5.3.1", "https://download.blender.org/release/Blender5.3/blender-5.3.1-linux-x64.tar.xz",
                                    "32949925325bb85ee4273ea4c05841aa7abad81c5549c1543409f6824bc182fe"};
constexpr std::string_view blenderProgram = "blender";
#endif
//! The download of a GitHub release goes to a URL longer than a header line that IXWebSocket reads, so the site of Rendavia serves the zip.
constexpr PinnedFile noorrayArchive{"NoorRay 0.1.6", "https://rendavia.marcelk.dev/downloads/noorray_blender-0.1.6.zip",
                                    "76cca0918098037606a392fdf49b0027e70a6723dd95aa533c39dbcfc7999614"};
//! NoorRay reads the DLSS Ray Reconstruction weights out of the Linux library on every platform.
constexpr PinnedFile dlssLibraryFile{"DLSS weights",
                                     "https://raw.githubusercontent.com/NVIDIA/DLSS/v310.9.16/lib/Linux_x86_64/rel/libnvidia-ngx-dlssd.so.310.9.16",
                                     "a5d59de18841f15779039dda567a15dd723ba737915f489271fdb5f109fbfb96"};
constexpr std::string_view dlssName = "libnvidia-ngx-dlssd.so.310.9.16";
constexpr int megabyte = 1024 * 1024;
constexpr std::string_view deviceMarker = "Rendavia device: ";

std::string_view cyclesDevice(const Device device) {
    switch (device) {
    case Device::Optix:
        return "OPTIX";
    case Device::Cuda:
        return "CUDA";
    case Device::Hip:
        return "HIP";
    case Device::Cpu:
        return "CPU";
    }
    std::unreachable();
}

std::string blendStem(std::string_view blendPath) {
    const std::size_t slash = blendPath.find_last_of('/');
    const std::string_view name = slash == std::string_view::npos ? blendPath : blendPath.substr(slash + 1);
    return std::string(name.substr(0, name.rfind(".blend")));
}

std::string hex(const std::span<const unsigned char> bytes) {
    constexpr std::string_view digits = "0123456789abcdef";
    std::string text;
    text.reserve(bytes.size() * 2);
    for (const unsigned char byte : bytes) {
        text.push_back(digits[byte >> 4]);
        text.push_back(digits[byte & 15]);
    }
    return text;
}

class Sha256 final {
public:
    Sha256() {
        mbedtls_sha256_init(&context);
        mbedtls_sha256_starts(&context, 0);
    }
    ~Sha256() { mbedtls_sha256_free(&context); }
    Sha256(const Sha256&) = delete;
    Sha256& operator=(const Sha256&) = delete;

    void update(std::string_view bytes) { mbedtls_sha256_update(&context, reinterpret_cast<const unsigned char*>(bytes.data()), bytes.size()); }
    std::string finish() {
        std::array<unsigned char, 32> digest{};
        mbedtls_sha256_finish(&context, digest.data());
        return hex(digest);
    }

private:
    mbedtls_sha256_context context;
};

//! Windows needs Winsock started for each user of sockets; the count of starts keeps the socket of the server working.
struct NetSystem {
    NetSystem() { ix::initNetSystem(); }
    ~NetSystem() { ix::uninitNetSystem(); }
    NetSystem(const NetSystem&) = delete;
    NetSystem& operator=(const NetSystem&) = delete;
};

Result<void> download(const PinnedFile& file, const std::filesystem::path& target, const StatusLine& status, std::stop_token stop) {
    RmlKit::Rpc::BlobFile output = RmlKit::Rpc::openBlobFile(target, "wb");
    if (!output)
        return fail("blender-download", utf8(target) + " cannot be written.");
    const NetSystem net;
    ix::HttpClient client;
    client.setTLSOptions(RmlKit::Rpc::systemTlsOptions());
    ix::HttpRequestArgsPtr request = client.createRequest(std::string(file.url));
    request->compress = false;
    request->transferTimeout = 6 * 60 * 60;
    Sha256 hash;
    bool written = true;
    request->onChunkCallback = [&](const std::string& chunk) {
        hash.update(chunk);
        if (std::fwrite(chunk.data(), 1, chunk.size(), output.get()) == chunk.size())
            return;
        written = false;
        request->cancel = true;
    };
    request->onProgressCallback = [&](const int current, const int total) {
        status(std::format("Downloading {}: {} of {} MB", file.name, current / megabyte, total / megabyte));
        return true;
    };
    const std::stop_callback cancelOnStop(stop, [&request] {
        request->cancel = true;
    });
    const ix::HttpResponsePtr response = client.get(std::string(file.url), request);
    if (std::fflush(output.get()) != 0)
        written = false;
    output.reset();
    if (stop.stop_requested())
        return RmlKit::Core::cancelled();
    if (!written)
        return fail("blender-download", utf8(target) + " cannot be written.");
    if (response->errorCode != ix::HttpErrorCode::Ok || response->statusCode != 200)
        return fail("blender-download", std::format("{} does not download from {}: {} {}", file.name, file.url, response->statusCode, response->errorMsg));
    if (hash.finish() != file.sha256)
        return fail("blender-hash", std::format("{} from {} has the wrong SHA-256.", file.name, file.url));
    return {};
}

class ZipArchive final {
public:
    explicit ZipArchive(zip_t* archive) : archive(archive) {}
    ~ZipArchive() {
        if (archive)
            zip_discard(archive);
    }
    ZipArchive(const ZipArchive&) = delete;
    ZipArchive& operator=(const ZipArchive&) = delete;

    zip_t* get() const { return archive; }

private:
    zip_t* archive;
};

struct ZipEntry {
    explicit ZipEntry(zip_file_t* file) : file(file) {}
    ~ZipEntry() {
        if (file)
            zip_fclose(file);
    }
    ZipEntry(const ZipEntry&) = delete;
    ZipEntry& operator=(const ZipEntry&) = delete;

    zip_file_t* file;
};

std::filesystem::path withoutFirstFolder(const std::filesystem::path& path) {
    std::filesystem::path rest;
    for (auto part = std::next(path.begin()); part != path.end(); ++part)
        rest /= *part;
    return rest;
}

Result<void> extractEntry(zip_t* archive, const zip_uint64_t index, const std::filesystem::path& target, std::vector<char>& buffer) {
    std::error_code error;
    if (std::filesystem::create_directories(target.parent_path(), error); error)
        return fail("blender-extract", std::format("{}: {}", utf8(target.parent_path()), error.message()));
    const ZipEntry entry(zip_fopen_index(archive, index, 0));
    if (!entry.file)
        return fail("blender-extract", std::format("{} cannot be read from the archive.", utf8(target)));
    RmlKit::Rpc::BlobFile output = RmlKit::Rpc::openBlobFile(target, "wb");
    if (!output)
        return fail("blender-extract", utf8(target) + " cannot be written.");
    for (zip_int64_t read = zip_fread(entry.file, buffer.data(), buffer.size()); read != 0; read = zip_fread(entry.file, buffer.data(), buffer.size())) {
        if (read < 0)
            return fail("blender-extract", std::format("{} is damaged in the archive.", utf8(target)));
        if (std::fwrite(buffer.data(), 1, static_cast<std::size_t>(read), output.get()) != static_cast<std::size_t>(read))
            return fail("blender-extract", utf8(target) + " cannot be written.");
    }
    if (std::fflush(output.get()) != 0)
        return fail("blender-extract", utf8(target) + " cannot be written.");
    return {};
}

Result<void> extractZip(const std::filesystem::path& archivePath, const std::filesystem::path& target, const bool stripFirstFolder) {
    int openError = 0;
    const ZipArchive archive(zip_open(utf8(archivePath).c_str(), ZIP_RDONLY, &openError));
    if (!archive.get())
        return fail("blender-extract", utf8(archivePath) + " is not a zip archive.");
    std::vector<char> buffer(megabyte);
    const zip_int64_t count = zip_get_num_entries(archive.get(), 0);
    for (zip_int64_t index = 0; index < count; ++index) {
        const char* name = zip_get_name(archive.get(), static_cast<zip_uint64_t>(index), 0);
        if (!name)
            return fail("blender-extract", utf8(archivePath) + " has an entry without a name.");
        const std::string_view entryName = name;
        if (entryName.ends_with('/'))
            continue;
        std::filesystem::path relative = RmlKit::Core::pathFromUtf8(name);
        if (stripFirstFolder)
            relative = withoutFirstFolder(relative);
        if (!isSafeRelative(relative))
            return fail("blender-extract", std::format("{} has the entry {} outside its folder.", utf8(archivePath), entryName));
        if (auto extracted = extractEntry(archive.get(), static_cast<zip_uint64_t>(index), target / relative, buffer); !extracted)
            return extracted;
    }
    return {};
}

#if PLATFORM_WINDOWS
Result<void> extractBlender(const std::filesystem::path& archive, const std::filesystem::path& target) {
    return extractZip(archive, target, true);
}
#else
Result<void> extractBlender(const std::filesystem::path& archive, const std::filesystem::path& target) {
    std::error_code error;
    if (std::filesystem::create_directories(target, error); error)
        return fail("blender-extract", std::format("{}: {}", utf8(target), error.message()));
    const std::vector<std::string> command{"tar", "-xJf", archive.string(), "-C", target.string(), "--strip-components=1", "--no-same-owner"};
    reproc::options options;
    options.redirect.in.type = reproc::redirect::discard;
    options.redirect.out.type = reproc::redirect::discard;
    options.redirect.err.type = reproc::redirect::pipe;
    reproc::process process;
    if (const std::error_code started = process.start(command, options))
        return fail("blender-extract", "tar does not start: " + started.message());
    std::string errors;
    static_cast<void>(reproc::drain(process, reproc::sink::null, reproc::sink::string(errors)));
    const auto [status, waited] = process.wait(reproc::infinite);
    if (waited || status != 0)
        return fail("blender-extract", "tar cannot extract " + utf8(archive) + ": " + errors);
    return {};
}
#endif

}

std::vector<std::string> renderArguments(const RenderRequest& request, const std::string_view pathsScript) {
    const std::filesystem::path blend = (request.project / RmlKit::Core::pathFromUtf8(request.blendPath.c_str())).make_preferred();
    return {"-b",
            "--factory-startup",
            "--disable-autoexec",
            "--addons",
            "bl_ext.system.noorray_blender",
            utf8(blend),
            "--python-expr",
            std::string(pathsScript),
            "-o",
            utf8(request.output / (blendStem(request.blendPath) + "_####")),
            "-s",
            std::to_string(request.startFrame),
            "-e",
            std::to_string(request.endFrame),
            "-a",
            "--",
            "--cycles-device",
            std::string(cyclesDevice(request.device))};
}

std::vector<std::string> deviceArguments(const std::string_view devicesScript) {
    return {"-b", "--factory-startup", "--python-expr", std::string(devicesScript)};
}

std::optional<Gpu> parseDeviceLine(std::string_view line) {
    if (!line.starts_with(deviceMarker))
        return std::nullopt;
    line.remove_prefix(deviceMarker.size());
    Gpu gpu;
    const std::size_t kindEnd = line.find(' ');
    if (kindEnd == std::string_view::npos)
        return std::nullopt;
    const std::string_view kind = line.substr(0, kindEnd);
    if (kind == "CPU")
        gpu.device = Device::Cpu;
    else if (kind == "OPTIX")
        gpu.device = Device::Optix;
    else if (kind == "CUDA")
        gpu.device = Device::Cuda;
    else if (kind == "HIP")
        gpu.device = Device::Hip;
    else
        return std::nullopt;
    line.remove_prefix(kindEnd + 1);
    const auto [indexEnd, indexError] = std::from_chars(line.data(), line.data() + line.size(), gpu.index);
    if (indexError != std::errc() || indexEnd == line.data() + line.size() || *indexEnd != ' ')
        return std::nullopt;
    const auto [memoryEnd, memoryError] = std::from_chars(indexEnd + 1, line.data() + line.size(), gpu.memoryBytes);
    if (memoryError != std::errc() || memoryEnd == line.data() + line.size() || *memoryEnd != ' ')
        return std::nullopt;
    const std::string_view rest(memoryEnd + 1, line.data() + line.size());
    const std::size_t locationEnd = rest.find(' ');
    if (locationEnd == 0 || locationEnd == std::string_view::npos || locationEnd + 1 == rest.size())
        return std::nullopt;
    gpu.location = rest.substr(0, locationEnd);
    gpu.name = rest.substr(locationEnd + 1);
    return gpu;
}

BlenderInstall::BlenderInstall(const std::filesystem::path& dataFolder) : root(dataFolder / "blender-5.3.1") {}

std::filesystem::path BlenderInstall::executable() const {
    return root / "blender" / blenderProgram;
}

bool BlenderInstall::isInstalled() const {
    std::error_code error;
    return std::filesystem::is_regular_file(executable(), error);
}

Result<SandboxCommand> BlenderInstall::command(std::vector<std::string> arguments, const std::filesystem::path& folder, const std::filesystem::path& project,
                                               const std::uint32_t memoryMegabytes, std::optional<Gpu> gpu) const {
    const std::filesystem::path home = folder / "home";
    const std::filesystem::path temporary = folder / "tmp";
    std::error_code error;
    for (const std::filesystem::path& created : {home, temporary})
        if (std::filesystem::create_directories(created, error); error)
            return fail("sandbox-folder", std::format("{}: {}", utf8(created), error.message()));
    std::vector<std::pair<std::string, std::string>> environment{{"HOME", utf8(home)},
                                                                 {"TMPDIR", utf8(temporary)},
                                                                 {"TEMP", utf8(temporary)},
                                                                 {"TMP", utf8(temporary)},
                                                                 {"BLENDER_USER_RESOURCES", utf8(home / "blender")},
                                                                 {"CUDA_CACHE_PATH", utf8(home / "cuda")},
                                                                 {"CUDA_DEVICE_ORDER", "PCI_BUS_ID"},
                                                                 {"OPENDLSS_RR_LIBRARY", utf8(root / "dlss" / dlssName)},
                                                                 {"PYTHONDONTWRITEBYTECODE", "1"},
                                                                 {"RENDAVIA_PROJECT", utf8(project)}};
    if constexpr (PLATFORM_WINDOWS) {
        for (const char* name : {"USERPROFILE", "APPDATA", "LOCALAPPDATA"})
            environment.emplace_back(name, utf8(home));
        //! An AppContainer cannot hide a GPU, so only CUDA, OptiX and HIP keep to it; -1 hides every GPU of the other runtime.
        if (gpu) {
            const bool hip = gpu->device == Device::Hip;
            environment.emplace_back("CUDA_VISIBLE_DEVICES", hip ? "-1" : std::to_string(gpu->index));
            environment.emplace_back("HIP_VISIBLE_DEVICES", hip ? std::to_string(gpu->index) : "-1");
        }
    }
    return SandboxCommand{.program = executable(),
                          .arguments = std::move(arguments),
                          .readable = root,
                          .writable = folder,
                          .environment = std::move(environment),
                          .memoryMegabytes = memoryMegabytes,
                          .gpu = std::move(gpu)};
}

Result<void> BlenderInstall::install(const StatusLine& status, std::stop_token stop) const {
    std::filesystem::path staging = root;
    staging += ".part";
    const std::filesystem::path downloads = staging / "downloads";
    std::error_code error;
    std::filesystem::remove_all(staging, error);
    if (std::filesystem::create_directories(downloads, error); error)
        return fail("blender-install", std::format("{}: {}", utf8(downloads), error.message()));
    const std::filesystem::path blender = staging / "blender";
    if (auto loaded = download(blenderArchive, downloads / "blender", status, stop); !loaded)
        return loaded;
    status("Extracting Blender");
    if (auto extracted = extractBlender(downloads / "blender", blender); !extracted)
        return extracted;
    if (auto loaded = download(noorrayArchive, downloads / "noorray.zip", status, stop); !loaded)
        return loaded;
    if (auto extracted = extractZip(downloads / "noorray.zip", blender / blenderSeries / "extensions" / "system" / "noorray_blender", false); !extracted)
        return extracted;
    if (std::filesystem::create_directories(staging / "dlss", error); error)
        return fail("blender-install", std::format("{}: {}", utf8(staging / "dlss"), error.message()));
    if (auto loaded = download(dlssLibraryFile, staging / "dlss" / dlssName, status, stop); !loaded)
        return loaded;
    std::filesystem::remove_all(downloads, error);
    std::filesystem::remove_all(root, error);
    if (std::filesystem::rename(staging, root, error); error)
        return fail("blender-install", std::format("{}: {}", utf8(root), error.message()));
    return {};
}

}
