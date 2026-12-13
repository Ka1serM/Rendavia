#include "RmlKit/UI/App.h"

#include "App/Views/JobsView.h"
#include "App/Views/LoginView.h"
#include "RmlKit/UI/Backend/OpenLink.h"
#include "Shared/Api.h"

using namespace RmlKit::UI;

namespace Rendavia::App {

namespace {
//! The web page reaches the hub through its own host at /rpc.
constexpr const char* hubUrl = PLATFORM_WEB ? "/rpc" : "ws://127.0.0.1:9080";
}

class App final : public Application {
public:
    App() : Application({.id = "dev.marcelk.rendavia", .server = hubUrl}) {
        getRouter().guard([this](const Rml::String& view) {
            return guard(view);
        });
        on("openDownloadPage", [this] {
            if (auto opened = openLink(hub().data.downloadUrl); !opened)
                linkError = opened.error().message;
        });
    }

private:
    Rml::String guard(const Rml::String& view) const {
        if (!session().loggedIn)
            return "login";
        if (me().ready && me().data.mustChange)
            return "change-password";
        if (view == "login" || view == "home")
            return "jobs";
        return view;
    }

    Query<Rendavia::hello> hub{this, "hub", [] {
                                   return Rendavia::protocolVersion;
                               }};
    Derived<bool> updateRequired{this, "updateRequired", [this] {
                                     return hub().ready && hub().data.protocolVersion != Rendavia::protocolVersion;
                                 }};
    Query<Rendavia::me> me{this, "me"};
    Effect guardMe{[this] {
        me();
        getRouter().recheck();
    }};
    State<Rml::String> linkError{this, "linkError"};
    LoginView login{this, getRouter()};
    JobsView jobs{this, getRouter(), getWindow()};
};

}

int main(int argc, char** argv) {
    return RmlKit::UI::run<Rendavia::App::App>(argc, argv);
}
