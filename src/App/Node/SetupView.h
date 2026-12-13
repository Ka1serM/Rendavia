#pragma once

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

#include "App/Node/Setup.h"
#include "RmlKit/UI/Models/Scope.h"
#include "RmlKit/UI/Models/State.h"
#include "Shared/Api.h"

namespace Rendavia::Node {

class SetupView final {
public:
    using Tested = std::function<void(const std::vector<Capability>&)>;

    SetupView(RmlKit::UI::Scope scope, std::uint32_t memoryMegabytes, Tested tested);

    void check(std::string image);

private:
    void recheck();
    void pull();
    void selfTest();
    void showLine(std::string_view line);

    std::uint32_t memoryMegabytes;
    Tested tested;
    RmlKit::UI::State<Rml::String> image;
    RmlKit::UI::State<SetupReport> report;
    RmlKit::UI::State<bool> busy;
    RmlKit::UI::State<Rml::String> line;
    RmlKit::UI::State<Rml::String> error;
    RmlKit::UI::State<bool> selfTested;
    RmlKit::UI::State<std::vector<Rml::String>> capabilityNames;
};

}
