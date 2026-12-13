#include "RmlKit/UI/App.h"

#include "App/Views/AdminView.h"
#if !PLATFORM_WEB
#include "App/Node/NodeService.h"
#endif
#include "App/Views/JobsView.h"
#include "App/Views/LoginView.h"
#include "App/Views/UploadView.h"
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
    App() : Application({.id = "dev.marcelk.rendavia", .server = hubUrl, .tray = !PLATFORM_WEB}) {
        getRouter().guard([this](const Rml::String& view) {
            return guard(view);
        });
        on("openDownloadPage", [this] {
            if (auto opened = openLink(hub().data.downloadUrl); !opened)
                linkError = opened.error().message;
        });
    }

private:
#if !PLATFORM_WEB
    void closeRequested() override {
        if (!node.hideOnClose())
            quit();
    }
#endif

    Rml::String guard(const Rml::String& view) const {
        if (!session().loggedIn)
            return "login";
        if (me().ready && me().data.mustChange)
            return "change-password";
        if (view == "login" || view == "home")
            return "jobs";
        if (view.starts_with("admin-") && !isAdmin())
            return "jobs";
        if (PLATFORM_WEB && view.starts_with("node"))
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
    Derived<bool> isAdmin{this, "isAdmin", [this] {
                              return me().ready && me().data.role == Role::Admin;
                          }};
    State<Rml::String> linkError{this, "linkError"};
    LoginView login{this, getRouter()};
    JobsView jobs{this, getRouter(), getWindow()};
    UploadView upload{this, getRouter(), getWindow(), [this](const std::int64_t job) {
                          jobs.open(job);
                      }};
    AdminView admin{this};
    State<bool> desktop{this, "desktop", !PLATFORM_WEB};
#if !PLATFORM_WEB
    Node::NodeService node{this,
                           {.appId = "dev.marcelk.rendavia",
                            .hubUrl = hubUrl,
                            .window = getWindow(),
                            .gpu = getRenderer().getDevice().getInfo().name,
                            .vramBytes = static_cast<std::int64_t>(getRenderer().getDevice().getInfo().memoryBytes),
                            .quit = [this] {
                                quit();
                            }}};
    Effect nodeImage{[this] {
        if (hub().ready)
            node.useImage(hub().data.image);
    }};
#endif
};

}

int main(int argc, char** argv) {
    return RmlKit::UI::run<Rendavia::App::App>(argc, argv);
}
