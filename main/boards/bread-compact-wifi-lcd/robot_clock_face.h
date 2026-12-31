#pragma once

#include <array>
#include <cstdint>
#include <string>

struct Sky {
    int16_t temp = 0;
    int16_t code = -1;
    bool day = true;
    bool operator==(const Sky&) const = default;
};

struct ClockFace {
    int hour = -1;
    int minute = 0;
    Sky now;
    static constexpr int kHours = 13;
    std::array<Sky, kHours> hourly{};
    std::string date{};
    int HourAt(int index) const { return hour < 0 ? -1 : (hour + index) % 24; }
    bool operator==(const ClockFace&) const = default;
};
