#pragma once

#include <expected>
#include <string>
#include <string_view>
#include <vector>

#include "RmlKit/Core/Error.h"
#include "Shared/Podman/PodmanRunner.h"

namespace Rendavia::Node {

struct SetupCheck {
    std::string name;
    bool passed = false;
    std::string problem;
    std::vector<std::string> fix;
};

struct SetupReport {
    std::vector<SetupCheck> checks;
    bool ready = false;
};

SetupReport checkSetup(std::string_view image);
std::expected<void, RmlKit::Core::Error> pullImage(std::string_view image, const Shared::LineHandler& lines);

}
