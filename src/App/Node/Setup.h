#pragma once

#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "App/Node/BlenderInstall.h"

namespace Rendavia::Node {

struct SetupCheck {
    std::string name;
    bool passed = false;
    std::string problem;
    std::vector<std::string> fix;
};

struct SetupReport {
    std::vector<SetupCheck> checks;
    std::vector<Gpu> gpus;
    std::string gpu;
    bool ready = false;
};

inline constexpr std::string_view blenderCheck = "Blender";

//! The GPU check starts Blender in the sandbox in the folder, so it also shows that the sandbox works on this PC.
SetupReport checkSetup(const BlenderInstall& blender, const std::filesystem::path& folder, std::string_view selectedGpu);
//! The GPU that renders for a ready report.
std::optional<Gpu> renderingGpu(const SetupReport& report);

}
