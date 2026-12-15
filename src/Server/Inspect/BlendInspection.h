#pragma once

#include <expected>
#include <filesystem>
#include <string>
#include <unordered_map>

#include "RmlKit/Core/Error.h"
#include "Server/Inspect/BlendFile.h"
#include "Shared/Api.h"

namespace Rendavia::Server {

struct InspectInput {
    std::string blendPath;
    //! The file on disk of each project path of the job.
    std::unordered_map<std::string, std::filesystem::path> files;
};

//! Reads the scene and the needed files of a job from its blend files, as inspect.py does in Blender after paths.py.
std::expected<InspectReport, RmlKit::Core::Error> inspectBlend(const InspectInput& input, const BlendLimits& limits);

}
