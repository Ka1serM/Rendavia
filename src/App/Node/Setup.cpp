#include "App/Node/Setup.h"

#include <charconv>
#include <fstream>
#include <utility>

namespace Rendavia::Node {

namespace {

using RmlKit::Core::Error;
using RmlKit::Core::fail;
using Shared::OutputStream;

constexpr int minimumPodmanMajor = 5;
constexpr std::string_view cdiGenerate = "sudo nvidia-ctk cdi generate --output=/etc/cdi/nvidia.yaml";

struct Captured {
    int status = 0;
    std::string out;
    std::string err;
};

std::expected<Captured, Error> capture(const std::vector<std::string>& arguments) {
    Captured captured;
    const auto status = Shared::runPodman(arguments, [&](OutputStream stream, std::string_view line) {
        (stream == OutputStream::Out ? captured.out : captured.err).append(line);
    });
    if (!status)
        return std::unexpected(status.error());
    captured.status = *status;
    return captured;
}

SetupCheck passed(std::string name) {
    return SetupCheck{.name = std::move(name), .passed = true};
}

SetupCheck failed(std::string name, std::string problem, std::vector<std::string> fix) {
    return SetupCheck{.name = std::move(name), .problem = std::move(problem), .fix = std::move(fix)};
}

std::vector<std::string> installPodman() {
    if constexpr (PLATFORM_WINDOWS)
        return {"winget install RedHat.Podman"};
    return {"sudo dnf install podman", "sudo apt install podman"};
}

int majorVersion(std::string_view version) {
    int major = 0;
    std::from_chars(version.data(), version.data() + version.size(), major);
    return major;
}

SetupCheck checkPodman() {
    const auto version = capture({"--version"});
    if (!version)
        return failed("Podman", "Podman is not installed: " + version.error().message, installPodman());
    if (version->status != 0)
        return failed("Podman", "podman --version failed: " + version->err, installPodman());
    const std::string_view text = version->out;
    const std::size_t digit = text.find_first_of("0123456789");
    if (digit == std::string_view::npos || majorVersion(text.substr(digit)) < minimumPodmanMajor)
        return failed("Podman", "Rendavia needs Podman 5 or later. This PC has: " + version->out, installPodman());
    return passed("Podman");
}

SetupCheck checkMachine() {
    const auto state = capture({"machine", "inspect", "--format", "{{.State}}"});
    if (!state)
        return failed("Podman machine", state.error().message, {"podman machine init", "podman machine start"});
    if (state->status != 0)
        return failed("Podman machine", "No Podman machine exists.", {"podman machine init", "podman machine start"});
    if (state->out != "running")
        return failed("Podman machine", "The Podman machine is " + state->out + ".", {"podman machine start"});
    return passed("Podman machine");
}

char firstCharacter(const char* path) {
    std::ifstream file(path);
    char value = '\0';
    file.get(value);
    return value;
}

bool deviceAccessBlocked() {
    return firstCharacter("/sys/fs/selinux/enforce") == '1' && firstCharacter("/sys/fs/selinux/booleans/container_use_devices") == '0';
}

std::vector<std::string> enableGpu() {
    if constexpr (PLATFORM_WINDOWS)
        return {"podman machine ssh \"sudo curl -fsSL -o /etc/yum.repos.d/nvidia-container-toolkit.repo "
                "https://nvidia.github.io/libnvidia-container/stable/rpm/nvidia-container-toolkit.repo\"",
                "podman machine ssh \"sudo dnf install -y nvidia-container-toolkit\"", "podman machine ssh \"" + std::string(cdiGenerate) + "\""};
    return {std::string(cdiGenerate)};
}

SetupCheck checkGpu() {
    const auto info = Shared::readPodmanInfo();
    if (!info)
        return failed("GPU", info.error().message, enableGpu());
    if (!info->gpu)
        return failed("GPU", "Podman has no CDI device nvidia.com/gpu=all. Install the NVIDIA driver and nvidia-container-toolkit, then make the CDI file.",
                      enableGpu());
    //! The render container keeps its SELinux label, so SELinux must let containers use the GPU device.
    if (deviceAccessBlocked())
        return failed("GPU", "SELinux does not let containers use the GPU.", {"sudo setsebool -P container_use_devices on"});
    return passed("GPU");
}

SetupCheck checkImage(std::string_view image) {
    if (!Shared::isRenderImage(image))
        return failed("Render image", "The hub named an image that is not the render image of Rendavia.", {});
    const auto exists = capture({"image", "exists", std::string(image)});
    if (!exists)
        return failed("Render image", exists.error().message, {"podman pull " + std::string(image)});
    if (exists->status != 0)
        return failed("Render image", "The render image is not on this PC.", {"podman pull " + std::string(image)});
    return passed("Render image");
}

}

SetupReport checkSetup(std::string_view image) {
    SetupReport report;
    const auto add = [&](SetupCheck check) {
        report.checks.push_back(std::move(check));
        return report.checks.back().passed;
    };
    if (!add(checkPodman()))
        return report;
    if constexpr (PLATFORM_WINDOWS)
        if (!add(checkMachine()))
            return report;
    if (!add(checkGpu()) || !add(checkImage(image)))
        return report;
    report.ready = true;
    return report;
}

std::expected<void, Error> pullImage(std::string_view image, const Shared::LineHandler& lines) {
    if (!Shared::isRenderImage(image))
        return fail("render-image", "The hub named an image that is not the render image of Rendavia.");
    const std::vector<std::string> arguments{"pull", std::string(image)};
    const auto status = Shared::runPodman(arguments, lines);
    if (!status)
        return std::unexpected(status.error());
    if (*status != 0)
        return fail("podman-pull", "podman pull failed with exit code " + std::to_string(*status));
    return {};
}

}
