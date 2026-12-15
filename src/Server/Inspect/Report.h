#pragma once

#include <expected>
#include <string_view>

#include "RmlKit/Core/Error.h"
#include "Shared/Api.h"

namespace Rendavia::Server {

std::expected<InspectReport, RmlKit::Core::Error> readReport(std::string_view json);

}
