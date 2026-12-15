#include "RmlKit/UI/App.h"

#include "App/Views/AdminView.h"
#if !PLATFORM_WEB
#include "App/Node/NodeService.h"
#endif
#include <cctype>

#include "App/Views/JobsView.h"
#include "App/Views/LoginView.h"
#include "App/Views/UploadView.h"
#include "RmlKit/UI/Backend/Dispatcher.h"
#include "RmlKit/UI/Backend/OpenLink.h"
#include "RmlKit/UI/Backend/Styles.h"
#include "RmlKit/UI/Models/Persisted.h"
#include "Shared/Api.h"

#if PLATFORM_WEB
#include <emscripten/em_js.h>
#endif

using namespace RmlKit::UI;

namespace Rendavia::App {

namespace {
//! The web page reaches the server through its own host at /rpc.
#if PLATFORM_WEB
constexpr const char* serverUrl = "/rpc";
#else
constexpr const char* serverUrl = RENDAVIA_SERVER_URL;
#endif

constexpr const char* latestRelease = "https://github.com/Ka1serM/Rendavia/releases/latest/download/";

#if PLATFORM_WEB
//! A phone, a tablet and a Mac get no file, because the app is only for Windows and Linux.
EM_JS(int, browserPlatform, (), {
    const agent = navigator.userAgent;
    if (/ Android | iPhone | iPad | Mobile | CrOS /.test(agent))
        return 0;
    if (/ Windows /.test(agent))
        return 1;
    return / Linux | X11 /.test(agent) ? 2 : 0;
});

Rml::String appFile() {
    switch (browserPlatform()) {
    case 1:
        return "Rendavia-windows-x64.exe";
    case 2:
        return "Rendavia-linux-x64";
    default:
        return {};
    }
}
#else
Rml::String appFile() {
    return {};
}
#endif

ColorScheme colorSchemeNamed(const Rml::String& name) {
    if (name == "light")
        return ColorScheme::Light;
    if (name == "dark")
        return ColorScheme::Dark;
    return ColorScheme::System;
}
}

class App final : public Application {
public:
    App() : Application({.id = "dev.marcelk.rendavia", .server = serverUrl, .tray = !PLATFORM_WEB}) {
        getRouter().guard([this](const Rml::String& view) {
            return guard(view);
        });
        on("nextColorScheme", [this] {
            colorScheme = colorScheme() == "system" ? "light" : colorScheme() == "light" ? "dark" : "system";
        });
        on("downloadApp", [this] {
            if (auto opened = openLink(latestRelease + appDownload()); !opened)
                linkError = opened.error().message;
        });
        on("openDownloadPage", [this] {
            //! The link comes from the server, so only a web page may open, never a file or another app.
            if (!serverInfo().data.downloadUrl.starts_with("https://")) {
                linkError = "The server sent a download link that is not a web page.";
                return;
            }
            if (auto opened = openLink(serverInfo().data.downloadUrl); !opened)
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
            return "account";
        if (view == "login")
            return "home";
        if (view.starts_with("admin-") && !isAdmin())
            return "home";
        if (PLATFORM_WEB && view.starts_with("node"))
            return "home";
        return view;
    }

    Query<Rendavia::hello> serverInfo{this, "serverInfo", [] {
                                          return Rendavia::protocolVersion;
                                      }};
    Derived<bool> updateRequired{this, "updateRequired", [this] {
                                     return serverInfo().ready && serverInfo().data.protocolVersion != Rendavia::protocolVersion;
                                 }};
    Query<Rendavia::me> me{this, "me"};
    Effect guardMe{[this] {
        me();
        getRouter().recheck();
    }};
    Derived<bool> isAdmin{this, "isAdmin", [this] {
                              return me().ready && me().data.role == Role::Admin;
                          }};
    Derived<bool> mustChangePassword{this, "mustChangePassword", [this] {
                                         return me().ready && me().data.mustChange;
                                     }};
    Derived<Rml::String> initials{this, "initials", [this] {
                                      Rml::String letters = session().user.substr(0, 2);
                                      for (char& letter : letters)
                                          letter = static_cast<char>(std::toupper(static_cast<unsigned char>(letter)));
                                      return letters;
                                  }};
    Derived<Rml::String> roleName{this, "roleName", [this]() -> Rml::String {
                                      return isAdmin() ? "Admin" : "Friend";
                                  }};
    State<Rml::String> linkError{this, "linkError"};
    Persisted<Rml::String> colorScheme{this, "colorScheme", "colorScheme", "system"};
    Effect applyColorScheme{[this] {
        Styles::setColorScheme(colorSchemeNamed(colorScheme()));
    }};
    LoginView login{this, getRouter()};
    JobsView jobs{this, getRouter(), getWindow(), getRenderer()};
    UploadView upload{this, getWindow(), [this](std::int64_t) {
                          jobs.refresh();
                      }};
    AdminView admin{this};
    State<bool> desktop{this, "desktop", !PLATFORM_WEB};
    State<Rml::String> appDownload{this, "appDownload", appFile()};
#if !PLATFORM_WEB
    Node::NodeService node{this,
                           {.appId = "dev.marcelk.rendavia",
                            .serverUrl = serverUrl,
                            .window = getWindow(),
                            .quit = [this] {
                                quit();
                            } }};
#else
    //! The web page has no node, but the home view lists its offers, and a list needs its variable.
    State<std::vector<Rml::String>> nodeOffers{this, "nodeOffers"};
#endif
};

}

int main(int argc, char** argv) {
    return RmlKit::UI::run<Rendavia::App::App>(argc, argv);
}
