#pragma once

#include <array>
#include <cstdint>

#include <lvgl.h>

namespace cst836u {
constexpr uint8_t kAddress = 0x15;  // 7-bit I2C
constexpr uint8_t kTouchCount = 0x02;
using Report = std::array<uint8_t, 5>;  // 0x02..0x06, first contact

inline bool Decode(const Report& report, lv_point_t& native) {
    const int contacts = report[0] & 0x0f;
    const int event = report[1] >> 6;
    // Ignore finger-up, reserved events and multi-touch on this single-pointer UI.
    if (contacts != 1 || (event != 0 && event != 2))
        return false;
    const int x = ((report[1] & 0x0f) << 8) | report[2];
    const int y = ((report[3] & 0x0f) << 8) | report[4];
    if (x >= 240 || y >= 320)
        return false;
    native = {x, y};  // LVGL maps the native portrait coordinates to the selected rotation.
    return true;
}
}  // namespace cst836u
