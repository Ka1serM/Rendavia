#include "App/Node/SetupView.h"

#include <stop_token>
#include <utility>

#include "RmlKit/UI/Backend/Dispatcher.h"
#include "RmlKit/UI/Models/Model.h"

namespace Rendavia::Node {

namespace {

using RmlKit::UI::Dispatcher;

bool onlyBlenderMissing(const SetupReport& checked) {
    return checked.checks.size() == 1 && checked.checks.front().name == blenderCheck && !checked.checks.front().passed;
}

}

SetupView::SetupView(RmlKit::UI::Scope scope, const std::filesystem::path& dataFolder, Ready ready)
    : ready(std::move(ready)), blender(dataFolder), checkFolder(dataFolder / "setup-check"), selectedGpu(scope, "nodeGpu", "node-gpu"), report{scope, "setup"},
      busy{scope, "setupBusy"}, line{scope, "setupLine"}, error{scope, "setupError"} {
    RmlKit::UI::Model& model = scope.getModel();
    model.on("checkSetup", [this] {
        recheck(true);
    });
    model.on("installBlender", [this] {
        install();
    });
    model.on("selectGpu", [this](const Rml::String& location) {
        selectedGpu = location;
        recheck(false);
    });
}

void SetupView::check() {
    recheck(true);
}

void SetupView::showLine(std::string_view text) {
    Dispatcher::postUi([this, text = Rml::String(text)]() mutable {
        line = std::move(text);
    });
}

void SetupView::recheck(const bool mayInstall) {
    if (busy()) {
        checkAgain = true;
        return;
    }
    checkAgain = false;
    busy = true;
    error = "";
    line = "Checking the setup";
    Dispatcher::run([this, mayInstall, selected = selectedGpu()](std::stop_token) {
        Dispatcher::postUi([this, mayInstall, checked = checkSetup(blender, checkFolder, selected)]() mutable {
            busy = false;
            if (mayInstall && onlyBlenderMissing(checked)) {
                report = std::move(checked);
                install();
                return;
            }
            finish(std::move(checked));
        });
    });
}

void SetupView::finish(SetupReport checked) {
    if (checkAgain) {
        checkAgain = false;
        report = std::move(checked);
        recheck(false);
        return;
    }
    std::optional<Gpu> gpu = renderingGpu(checked);
    report = std::move(checked);
    ready(std::move(gpu));
}

void SetupView::install() {
    if (busy())
        return;
    busy = true;
    error = "";
    line = "Installing Blender";
    Dispatcher::run([this](std::stop_token stop) {
        auto installed = blender.install(
            [this](std::string_view text) {
                showLine(text);
            },
            stop);
        Dispatcher::postUi([this, installed = std::move(installed)] {
            busy = false;
            if (!installed) {
                error = installed.error().message;
                finish(report());
                return;
            }
            recheck(false);
        });
    });
}

}
