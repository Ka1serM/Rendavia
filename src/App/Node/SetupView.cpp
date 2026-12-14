#include "App/Node/SetupView.h"

#include <algorithm>
#include <ranges>
#include <stop_token>
#include <utility>

#include "RmlKit/UI/Backend/Dispatcher.h"
#include "RmlKit/UI/Models/Model.h"

namespace Rendavia::Node {

namespace {

using RmlKit::UI::Dispatcher;

//! Only a missing render image fails while Podman and the GPU pass, so the node pulls it on its own.
bool onlyImageMissing(const SetupReport& checked) {
    return !checked.ready && !checked.checks.empty() && checked.checks.back().name == "Render image" &&
           std::ranges::all_of(checked.checks | std::views::take(checked.checks.size() - 1), &SetupCheck::passed);
}

}

SetupView::SetupView(RmlKit::UI::Scope scope, Ready ready)
    : ready(std::move(ready)), image{scope, "setupImage"}, report{scope, "setup"}, busy{scope, "setupBusy"}, line{scope, "setupLine"},
      error{scope, "setupError"} {
    RmlKit::UI::Model& model = scope.getModel();
    model.on("checkSetup", [this] {
        recheck(true);
    });
    model.on("pullImage", [this] {
        pull();
    });
}

void SetupView::check(std::string value) {
    image = std::move(value);
    recheck(true);
}

void SetupView::showLine(std::string_view text) {
    Dispatcher::postUi([this, text = Rml::String(text)]() mutable {
        line = std::move(text);
    });
}

void SetupView::recheck(const bool mayPull) {
    if (busy())
        return;
    busy = true;
    error = "";
    line = "Checking the setup";
    Dispatcher::run([this, mayPull, reference = image()](std::stop_token) {
        Dispatcher::postUi([this, mayPull, checked = checkSetup(reference)]() mutable {
            busy = false;
            if (mayPull && onlyImageMissing(checked)) {
                report = std::move(checked);
                pull();
                return;
            }
            finish(std::move(checked));
        });
    });
}

void SetupView::finish(SetupReport checked) {
    const bool passed = checked.ready;
    report = std::move(checked);
    ready(passed);
}

void SetupView::pull() {
    if (busy())
        return;
    busy = true;
    error = "";
    line = "Pulling the render image";
    Dispatcher::run([this, reference = image()](std::stop_token) {
        auto pulled = pullImage(reference, [this](Shared::OutputStream, std::string_view text) {
            showLine(text);
        });
        Dispatcher::postUi([this, pulled = std::move(pulled)] {
            busy = false;
            if (!pulled) {
                error = pulled.error().message;
                finish(report());
                return;
            }
            recheck(false);
        });
    });
}

}
