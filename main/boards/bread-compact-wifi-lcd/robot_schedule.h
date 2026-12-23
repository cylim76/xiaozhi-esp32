#pragma once

#include <cstdint>
#include <ctime>

// Persist absolute minutes, not a recurring alarm. A manual choice before SNTP is held
// until we can compute its first opposite transition from local time.
namespace robot_schedule {
constexpr int32_t kAwaitClock = -1;

inline int32_t NextChange(std::tm local, bool night) {
    if (local.tm_year < 125)
        return kAwaitClock;
    const int hour = night ? 7 : 22;
    if (local.tm_hour >= hour)
        ++local.tm_mday;
    local.tm_hour = hour;
    local.tm_min = local.tm_sec = 0;
    local.tm_isdst = -1;
    const auto target = std::mktime(&local);
    return target < 0 ? kAwaitClock : static_cast<int32_t>(target / 60);
}

inline bool Resolve(std::tm local, std::time_t now, bool night, int32_t& hold) {
    if (local.tm_year < 125)
        return night;
    if (hold == kAwaitClock)
        hold = NextChange(local, night);
    if (hold == kAwaitClock || hold > now / 60)
        return night;
    hold = 0;
    return local.tm_hour >= 22 || local.tm_hour < 7;
}
}  // namespace robot_schedule
