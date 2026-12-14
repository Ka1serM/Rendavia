#include <algorithm>
#include <chrono>
#include <string>
#include <thread>
#include <vector>

#include <doctest/doctest.h>

#include "Shared/Podman/PodmanRunner.h"

using namespace Rendavia;
using namespace Rendavia::Shared;

namespace {

struct CollectedLines {
    std::vector<std::string> out;
    std::vector<std::string> err;

    LineHandler handler() {
        return [this](OutputStream stream, std::string_view line) {
            (stream == OutputStream::Out ? out : err).emplace_back(line);
        };
    }
};

}

TEST_CASE("render arguments follow the render image contract") {
    const RenderOptions options{.image = "ghcr.io/ka1serm/rendavia-render@sha256:abc",
                                .workspace = "/work/job1",
                                .output = "/work/out1",
                                .memoryMegabytes = 16384,
                                .blendPath = "scenes/shot.blend",
                                .startFrame = 5,
                                .endFrame = 9,
                                .device = Device::Optix};
    const std::vector<std::string> expected{"run",
                                            "--name",
                                            "task-7",
                                            "--rm",
                                            "--replace",
                                            "--pull=never",
                                            "--network=none",
                                            "--read-only",
                                            "--cap-drop=all",
                                            "--security-opt=no-new-privileges",
                                            "--userns=keep-id",
                                            "--pids-limit=4096",
                                            "--ulimit=core=0",
                                            "--memory=16384m",
                                            "--memory-swap=16384m",
                                            "--tmpfs",
                                            "/tmp:rw,nosuid,nodev,noexec",
                                            "--device",
                                            "nvidia.com/gpu=all",
                                            "-v",
                                            "/work/job1:/job/project:rw,Z",
                                            "-v",
                                            "/work/out1:/job/out:rw,Z",
                                            "ghcr.io/ka1serm/rendavia-render@sha256:abc",
                                            "blender",
                                            "-b",
                                            "--factory-startup",
                                            "--disable-autoexec",
                                            "--addons",
                                            "bl_ext.system.noorray_blender",
                                            "/job/project/scenes/shot.blend",
                                            "--python-expr",
                                            "import os\nif os.path.exists('/opt/rendavia/paths.py'): exec(compile(open('/opt/rendavia/paths.py').read(), 'paths.py', 'exec'))",
                                            "-o",
                                            "/job/out/shot_####",
                                            "-s",
                                            "5",
                                            "-e",
                                            "9",
                                            "-a",
                                            "--",
                                            "--cycles-device",
                                            "OPTIX"};
    CHECK(renderArguments("task-7", options) == expected);
}

TEST_CASE("a node runs only the render image named by its digest") {
    const std::string digest(64, 'a');
    CHECK(isRenderImage("ghcr.io/ka1serm/rendavia-render@sha256:" + digest));
    CHECK_FALSE(isRenderImage("ghcr.io/ka1serm/rendavia-render:latest"));
    CHECK_FALSE(isRenderImage("ghcr.io/evil/rendavia-render@sha256:" + digest));
    CHECK_FALSE(isRenderImage("ghcr.io/ka1serm/rendavia-render@sha256:" + std::string(64, 'A')));
    CHECK_FALSE(isRenderImage("ghcr.io/ka1serm/rendavia-render@sha256:" + digest + "x"));
    CHECK_FALSE(isRenderImage("--privileged"));
}

TEST_CASE("inspect arguments mount the project read-only and use no GPU") {
    const InspectOptions options{.image = "image@sha256:abc", .workspace = "/work/job1", .memoryMegabytes = 4096, .blendPath = "shot.blend"};
    const std::vector<std::string> arguments = inspectArguments("inspect-1", options);
    const std::vector<std::string> tail{"image@sha256:abc",
                                        "blender",
                                        "-b",
                                        "--factory-startup",
                                        "--disable-autoexec",
                                        "--addons",
                                        "bl_ext.system.noorray_blender",
                                        "/job/project/shot.blend",
                                        "--python-expr",
                                        "import os\nif os.path.exists('/opt/rendavia/paths.py'): exec(compile(open('/opt/rendavia/paths.py').read(), 'paths.py', 'exec'))",
                                        "--python",
                                        "/opt/rendavia/inspect.py"};
    CHECK(std::ranges::find(arguments, "--device") == arguments.end());
    CHECK(std::ranges::find(arguments, "--security-opt=label=disable") == arguments.end());
    CHECK(std::ranges::find(arguments, "/work/job1:/job/project:ro,Z") != arguments.end());
    CHECK(std::vector(arguments.end() - static_cast<std::ptrdiff_t>(tail.size()), arguments.end()) == tail);
}

TEST_SUITE("podman") {
    TEST_CASE("a container streams stdout and stderr lines and returns its exit code") {
        PodmanRunner runner("rendavia-test-echo");
        const std::vector<std::string> arguments{
            "run", "--rm", "--name", runner.name(), "debian:13-slim", "sh", "-c", "echo one; echo two; echo three >&2; printf four; exit 3"};
        CollectedLines lines;
        const auto status = runner.run(arguments, lines.handler());
        CHECK(status.has_value());
        if (!status)
            return;
        CHECK(*status == 3);
        CHECK(lines.out == std::vector<std::string>{"one", "two", "four"});
        CHECK(lines.err == std::vector<std::string>{"three"});
    }

    TEST_CASE("cancel stops a running container") {
        PodmanRunner runner("rendavia-test-cancel");
        const std::vector<std::string> arguments{"run", "--rm", "--name", runner.name(), "debian:13-slim", "sleep", "300"};
        const auto begin = std::chrono::steady_clock::now();
        std::thread canceller([&runner] {
            std::this_thread::sleep_for(std::chrono::seconds(2));
            runner.cancel();
        });
        CollectedLines lines;
        const auto status = runner.run(arguments, lines.handler());
        canceller.join();
        CHECK_FALSE(status.has_value());
        if (status)
            return;
        CHECK(status.error().isCancelled());
        CHECK(std::chrono::steady_clock::now() - begin < std::chrono::seconds(30));
    }

    TEST_CASE("a cancelled runner does not start a container") {
        PodmanRunner runner("rendavia-test-cancelled");
        runner.cancel();
        const std::vector<std::string> arguments{"run", "--rm", "--name", runner.name(), "debian:13-slim", "true"};
        const auto status = runner.run(arguments, CollectedLines{}.handler());
        CHECK_FALSE(status.has_value());
        if (status)
            return;
        CHECK(status.error().isCancelled());
    }

    TEST_CASE("podman info gives the version") {
        const auto info = readPodmanInfo();
        CHECK(info.has_value());
        if (!info)
            return;
        CHECK_FALSE(info->version.empty());
        MESSAGE("podman ", info->version, ", GPU through CDI: ", info->gpu);
    }
}
