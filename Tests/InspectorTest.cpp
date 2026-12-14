#include <cstdlib>
#include <filesystem>
#include <string>

#include <doctest/doctest.h>

#include "Hub/Inspect/Report.h"
#include "Shared/Podman/PodmanRunner.h"

using namespace Rendavia;
using namespace Rendavia::Hub;

namespace {

const std::filesystem::path selfTest = std::filesystem::path(__FILE__).parent_path().parent_path() / "RenderImage" / "SelfTest";

std::string image() {
    const char* value = std::getenv("RENDAVIA_IMAGE");
    return value ? value : "ghcr.io/ka1serm/rendavia-render:blender-5.3.1-noorray-0.1.5";
}

//! Runs inspect.py in the real image as a node does and gives the report line without its marker.
std::string inspect(const std::filesystem::path& project, const std::string& blendPath) {
    Shared::PodmanRunner runner("rendavia-inspect-test");
    const auto arguments =
        Shared::inspectArguments(runner.name(), {.image = image(), .workspace = project, .memoryMegabytes = 4096, .blendPath = blendPath});
    constexpr std::string_view marker = "RENDAVIA_REPORT ";
    std::string report;
    const auto status = runner.run(arguments, [&](Shared::OutputStream, std::string_view line) {
        if (line.starts_with(marker))
            report = line.substr(marker.size());
    });
    CHECK(status);
    CHECK(status.value_or(1) == 0);
    return report;
}

}

TEST_CASE("inspect.py in the real image reports the scene and the missing files" * doctest::test_suite("podman")) {
    const std::filesystem::path project = std::filesystem::temp_directory_path() / "RendaviaInspectorTest";
    std::filesystem::remove_all(project);
    std::filesystem::create_directories(project / "MissingVdb");
    std::filesystem::copy_file(selfTest / "Cycles.blend", project / "Cycles.blend");
    std::filesystem::copy_file(selfTest / "MissingVdb" / "MissingVdb.blend", project / "MissingVdb" / "MissingVdb.blend");

    const auto cycles = readReport(inspect(project, "Cycles.blend"));
    CHECK(cycles);
    if (cycles) {
        CHECK(cycles->blendPath == "Cycles.blend");
        CHECK(cycles->engine == Engine::Cycles);
        CHECK(cycles->width > 0);
        CHECK(cycles->missing.empty());
    }

    const auto vdb = readReport(inspect(project, "MissingVdb/MissingVdb.blend"));
    CHECK(vdb);
    if (vdb && !vdb->missing.empty()) {
        CHECK(vdb->missing.front().path == "MissingVdb/vdb/smoke_0001.vdb");
        CHECK(!vdb->missing.front().outsideProject);
    } else {
        CHECK(false);
    }
    std::filesystem::remove_all(project);
}

TEST_CASE("readReport reads enums as strings and refuses unknown fields") {
    const auto report = readReport(
        R"({"blendPath":"a.blend","engine":"NoorRay","frameStart":1,"frameEnd":4,"frameStep":1,"width":8,"height":8,"outputFormat":"PNG","video":false,"missing":[{"path":"/x.vdb","absolute":true,"outsideProject":true}]})");
    CHECK(report);
    if (!report)
        return;
    CHECK(report->engine == Engine::NoorRay);
    CHECK(report->frameEnd == 4);
    CHECK(report->missing.front().absolute);
    CHECK(!readReport(R"({"engine":"Unknown"})"));
    CHECK(!readReport(R"({"extra":1})"));
}
