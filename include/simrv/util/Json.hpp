/** @file Json.hpp */
#pragma once

#include <string>

#include "simrv/third_party/nlohmann/json.hpp"

namespace simrv::util {

using Json = nlohmann::json;

/** Return a current UTC timestamp in ISO 8601 form with millisecond precision. */
auto utc_timestamp() -> std::string;

}  // namespace simrv::util
