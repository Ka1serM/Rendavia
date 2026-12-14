#pragma once

#include <functional>
#include <string>

#include "App/Node/Setup.h"
#include "RmlKit/UI/Models/Scope.h"
#include "RmlKit/UI/Models/State.h"

namespace Rendavia::Node {

class SetupView final {
public:
    using Ready = std::function<void(bool ready)>;

    SetupView(RmlKit::UI::Scope scope, Ready ready);

    void check(std::string image);

private:
    void recheck(bool mayPull);
    void pull();
    void finish(SetupReport checked);
    void showLine(std::string_view line);

    Ready ready;
    RmlKit::UI::State<Rml::String> image;
    RmlKit::UI::State<SetupReport> report;
    RmlKit::UI::State<bool> busy;
    RmlKit::UI::State<Rml::String> line;
    RmlKit::UI::State<Rml::String> error;
};

}
