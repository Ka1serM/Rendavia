#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include <doctest/doctest.h>

#include "App/Node/Sandbox.h"

using namespace Rendavia::Node;

namespace {

struct Folders {
    std::filesystem::path root = std::filesystem::temp_directory_path() / "RendaviaSandboxTest";
    std::filesystem::path readable = root / "readable";
    std::filesystem::path writable = root / "writable";
    std::filesystem::path secret = root / "secret";

    Folders() {
        std::filesystem::remove_all(root);
        for (const auto& folder : {readable, writable, secret})
            std::filesystem::create_directories(folder);
        std::ofstream(readable / "scene.txt") << "scene";
        std::ofstream(secret / "key.txt") << "key";
    }
    ~Folders() { std::filesystem::remove_all(root); }

    SandboxCommand shell(const std::string& script) const {
#if PLATFORM_WINDOWS
        const std::filesystem::path program = std::filesystem::path(std::getenv("SystemRoot")) / "System32" / "cmd.exe";
        std::vector<std::string> arguments{"/d", "/c", script};
#else
        const std::filesystem::path program = "/bin/sh";
        std::vector<std::string> arguments{"-c", script};
#endif
        return {.program = program,
                .arguments = std::move(arguments),
                .readable = readable,
                .writable = writable,
                .environment = {{"PATH", "/usr/bin:/bin"}, {"SECRET", secret.string()}},
                .memoryMegabytes = 1024};
    }
};

struct Run {
    std::vector<std::string> lines;
    int status = -1;
};

Run run(const SandboxCommand& command) {
    Run result;
    Sandbox sandbox;
    const auto status = sandbox.run(command, [&](std::string_view line) {
        result.lines.emplace_back(line);
    });
    CHECK_MESSAGE(status, (status ? std::string() : status.error().message));
    result.status = status.value_or(-1);
    return result;
}

}

TEST_CASE("the line splitter cuts at line feeds and carriage returns and keeps the last part until the flush") {
    std::vector<std::string> lines;
    const LineHandler handler = [&](std::string_view line) {
        lines.emplace_back(line);
    };
    LineSplitter splitter(handler);
    splitter.add("one\ntw");
    splitter.add("o\r\nthr");
    CHECK(lines == std::vector<std::string>{"one", "two"});
    splitter.flush();
    CHECK(lines == std::vector<std::string>{"one", "two", "thr"});
}

TEST_SUITE("sandbox") {
    TEST_CASE("a program in the sandbox gives its output lines and its exit code") {
        const Folders folders;
#if PLATFORM_WINDOWS
        const Run result = run(folders.shell("echo one& 1>&2 echo two& <nul set /p =three& exit /b 3"));
#else
        const Run result = run(folders.shell("echo one; echo two >&2; printf three; exit 3"));
#endif
        CHECK(result.status == 3);
        CHECK(result.lines == std::vector<std::string>{"one", "two", "three"});
    }

    TEST_CASE("a program in the sandbox reads its folder, writes only its writable folder and sees no other files of the user") {
        const Folders folders;
#if PLATFORM_WINDOWS
        const std::string readable = folders.readable.string();
        const SandboxCommand command = folders.shell("type \"" + readable
                                                     + "\\scene.txt\"& echo.& "
                                                       "(echo out> rendered.txt) && echo wrote& "
                                                       "(echo no> \""
                                                     + readable
                                                     + "\\scene.txt\") 2>nul || echo readonly& "
                                                       "(type \"%SECRET%\\key.txt\") 2>nul || echo hidden& echo 0");
#else
        SandboxCommand command = folders.shell("cat \"$1\"/scene.txt && echo; "
                                               "echo out > rendered.txt && echo wrote; "
                                               "{ echo no > \"$1\"/scene.txt; } 2>/dev/null || echo readonly; "
                                               "cat \"$SECRET\"/key.txt 2>/dev/null || echo hidden; "
                                               "ls /tmp | wc -l");
        command.arguments.push_back("sh");
        command.arguments.push_back(folders.readable.string());
#endif
        const Run checked = run(command);
        CHECK(checked.status == 0);
        CHECK(checked.lines == std::vector<std::string>{"scene", "wrote", "readonly", "hidden", "0"});
        CHECK(std::filesystem::exists(folders.writable / "rendered.txt"));
        std::ifstream scene(folders.readable / "scene.txt");
        CHECK(std::string(std::istreambuf_iterator<char>(scene), {}) == "scene");
    }

#if !PLATFORM_WINDOWS
    TEST_CASE("a program in the sandbox has no network") {
        const Folders folders;
        const Run result = run(folders.shell("cat /proc/net/dev | tail -n +3 | cut -d: -f1 | tr -d ' '"));
        CHECK(result.status == 0);
        CHECK(result.lines == std::vector<std::string>{"lo"});
    }
#endif

    TEST_CASE("cancel stops a running program") {
        const Folders folders;
        Sandbox sandbox;
        const auto begin = std::chrono::steady_clock::now();
        std::thread canceller([&sandbox] {
            std::this_thread::sleep_for(std::chrono::seconds(1));
            sandbox.cancel();
        });
#if PLATFORM_WINDOWS
        const auto status = sandbox.run(folders.shell("ping -n 300 127.0.0.1 >nul"), [](std::string_view) {});
#else
        const auto status = sandbox.run(folders.shell("sleep 300"), [](std::string_view) {});
#endif
        canceller.join();
        CHECK_FALSE(status);
        if (!status)
            CHECK(status.error().isCancelled());
        CHECK(std::chrono::steady_clock::now() - begin < std::chrono::seconds(30));
    }

    TEST_CASE("a cancelled sandbox does not start the program") {
        const Folders folders;
        Sandbox sandbox;
        sandbox.cancel();
        const auto status = sandbox.run(folders.shell("true"), [](std::string_view) {});
        CHECK_FALSE(status);
        if (!status)
            CHECK(status.error().isCancelled());
    }
}
