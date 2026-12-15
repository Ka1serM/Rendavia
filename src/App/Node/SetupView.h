#pragma once

#include <filesystem>
#include <functional>
#include <optional>
#include <string>

#include "App/Node/Setup.h"
#include "RmlKit/UI/Models/Persisted.h"
#include "RmlKit/UI/Models/Scope.h"
#include "RmlKit/UI/Models/State.h"

namespace Rendavia::Node {

class SetupView final {
public:
    //! Gives the GPU that renders, or nothing when this PC cannot render.
    using Ready = std::function<void(std::optional<Gpu> gpu)>;

    SetupView(RmlKit::UI::Scope scope, const std::filesystem::path& dataFolder, Ready ready);

    void check();

private:
    void recheck(bool mayInstall);
    void install();
    void finish(SetupReport checked);
    void showLine(std::string_view line);

    Ready ready;
    BlenderInstall blender;
    std::filesystem::path checkFolder;
    RmlKit::UI::Persisted<Rml::String> selectedGpu;
    //! A GPU that the user selects during a check starts one more check after it.
    bool checkAgain = false;
    RmlKit::UI::State<SetupReport> report;
    RmlKit::UI::State<bool> busy;
    RmlKit::UI::State<Rml::String> line;
    RmlKit::UI::State<Rml::String> error;
};

}
