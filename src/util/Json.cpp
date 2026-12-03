/** @file Json.cpp */
#include "simrv/util/Json.hpp"

#include <chrono>
#include <ctime>
#include <format>

namespace simrv::util {

auto utc_timestamp() -> std::string {
    const auto now = std::chrono::system_clock::now();
    const auto millis = std::chrono::duration_cast<std::chrono::milliseconds>(
                            now.time_since_epoch())
                            .count();
    const auto seconds = std::chrono::duration_cast<std::chrono::seconds>(
                             std::chrono::milliseconds(millis))
                             .count();
    const auto remainder = millis - seconds * 1000;
    const std::time_t time = static_cast<std::time_t>(seconds);
    std::tm utc{};
    if (gmtime_r(&time, &utc) == nullptr) return {};
    return std::format("{:04}-{:02}-{:02}T{:02}:{:02}:{:02}.{:03}Z", utc.tm_year + 1900,
                       utc.tm_mon + 1, utc.tm_mday, utc.tm_hour, utc.tm_min, utc.tm_sec,
                       remainder);
}

}  // namespace simrv::util
