#pragma once

#include <span>
#include <string_view>

namespace Rendavia::Hub {

//! Migration i takes the database from PRAGMA user_version i to i + 1.
std::span<const std::string_view> migrations();

}
