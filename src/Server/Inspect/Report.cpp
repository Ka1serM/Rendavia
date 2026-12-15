#include "Server/Inspect/Report.h"

#include "Shared/ApiJson.h"

namespace Rendavia::Server {

std::expected<InspectReport, RmlKit::Core::Error> readReport(std::string_view json) {
    InspectReport report;
    if (const auto error = glz::read_json(report, json))
        return RmlKit::Core::fail("inspect-report", "The inspection report is not valid: " + glz::format_error(error, json));
    return report;
}

}
