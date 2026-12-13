#include "App/Node/SetupView.h"

#include <array>
#include <filesystem>
#include <format>
#include <stop_token>
#include <utility>

#include <SDL3/SDL_filesystem.h>

#include "App/Node/SelfTest.h"
#include "RmlKit/UI/Backend/Dispatcher.h"
#include "RmlKit/UI/Models/Model.h"

namespace Rendavia::Node {

namespace {

using RmlKit::UI::Dispatcher;

Rml::String capabilityName(Capability capability) {
    constexpr std::array engines{"Cycles", "Eevee", "Workbench", "NoorRay", "Other"};
    constexpr std::array devices{"OptiX", "CUDA", "HIP", "CPU"};
    return std::format("{} on {}", engines[std::to_underlying(capability.engine)], devices[std::to_underlying(capability.device)]);
}

}

SetupView::SetupView(RmlKit::UI::Scope scope, std::uint32_t memoryMegabytes, Tested tested)
    : memoryMegabytes(memoryMegabytes), tested(std::move(tested)), image{scope, "setupImage"}, report{scope, "setup"}, busy{scope, "setupBusy"},
      line{scope, "setupLine"}, error{scope, "setupError"}, selfTested{scope, "selfTested"}, capabilityNames{scope, "capabilities"} {
    RmlKit::UI::Model& model = scope.getModel();
    model.on("checkSetup", [this] {
        recheck();
    });
    model.on("pullImage", [this] {
        pull();
    });
    model.on("runSelfTest", [this] {
        selfTest();
    });
}

void SetupView::check(std::string value) {
    image = std::move(value);
    recheck();
}

void SetupView::showLine(std::string_view text) {
    Dispatcher::postUi([this, text = Rml::String(text)]() mutable {
        line = std::move(text);
    });
}

void SetupView::recheck() {
    if (busy())
        return;
    busy = true;
    error = "";
    Dispatcher::run([this, reference = image()](std::stop_token) {
        Dispatcher::postUi([this, checked = checkSetup(reference)]() mutable {
            report = std::move(checked);
            busy = false;
        });
    });
}

void SetupView::pull() {
    if (busy())
        return;
    busy = true;
    error = "";
    Dispatcher::run([this, reference = image()](std::stop_token) {
        auto pulled = pullImage(reference, [this](Shared::OutputStream, std::string_view text) {
            showLine(text);
        });
        Dispatcher::postUi([this, pulled = std::move(pulled)] {
            busy = false;
            if (!pulled) {
                error = pulled.error().message;
                return;
            }
            recheck();
        });
    });
}

void SetupView::selfTest() {
    if (busy() || !report().ready)
        return;
    const char* base = SDL_GetBasePath();
    if (!base) {
        error = SDL_GetError();
        return;
    }
    std::error_code tempError;
    const std::filesystem::path temp = std::filesystem::temp_directory_path(tempError);
    if (tempError) {
        error = tempError.message();
        return;
    }
    busy = true;
    error = "";
    SelfTestOptions options{
        .image = image(), .scenes = std::filesystem::path(base) / "SelfTest", .workFolder = temp / "rendavia-self-test", .memoryMegabytes = memoryMegabytes};
    Dispatcher::run([this, options = std::move(options)](std::stop_token stop) {
        auto result = runSelfTest(options, stop, [this](Shared::OutputStream, std::string_view text) {
            showLine(text);
        });
        Dispatcher::postUi([this, result = std::move(result)]() mutable {
            busy = false;
            selfTested = true;
            if (!result) {
                error = result.error().message;
                return;
            }
            std::vector<Rml::String> names;
            for (const Capability capability : *result)
                names.push_back(capabilityName(capability));
            capabilityNames = std::move(names);
            tested(*result);
        });
    });
}

}
