#include "RmlKit/UI/App.h"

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
        getRouter().guard([this](const Rml::String& view) -> Rml::String {
            return session().loggedIn || view == "login" ? view : "login";
        });
    }

private:
    Query<Rendavia::hello> hub{this, "hub", [] {
                                   return Rendavia::protocolVersion;
                               }};
};

}

int main(int argc, char** argv) {
    return RmlKit::UI::run<Rendavia::App::App>(argc, argv);
}
