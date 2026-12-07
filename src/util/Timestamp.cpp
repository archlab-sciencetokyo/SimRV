/**
 * @file Timestamp.cpp
 * @brief Timestamp formatting utilities implementation.
 */
#include "simrv/util/Timestamp.hpp"

#include <chrono>
#include <ctime>
#include <format>

namespace simrv::util {

auto utc_timestamp() -> std::string {
    const auto now = std::chrono::system_clock::now();
    const auto millis =
        std::chrono::duration_cast<std::chrono::milliseconds>(now.time_since_epoch()) % 1000;
    const auto time = std::chrono::system_clock::to_time_t(now);
    std::tm utc{};
    gmtime_r(&time, &utc);
    return std::format("{:04}-{:02}-{:02}T{:02}:{:02}:{:02}.{:03}Z", utc.tm_year + 1900,
                       utc.tm_mon + 1, utc.tm_mday, utc.tm_hour, utc.tm_min, utc.tm_sec,
                       millis.count());
}

}  // namespace simrv::util
