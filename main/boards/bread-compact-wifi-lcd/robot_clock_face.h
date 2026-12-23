#pragma once

#include <array>
#include <cstdint>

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
    std::array<Sky, 5> next{};
    bool operator==(const ClockFace&) const = default;
};
