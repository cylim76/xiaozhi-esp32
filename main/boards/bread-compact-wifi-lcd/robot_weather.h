#pragma once

#include "robot_clock_face.h"

#include <cstdint>
#include <mutex>
#include <string>

// Coordinates are integer tenths of a degree. No precise GPS or arbitrary URLs are stored.
class RobotWeather {
public:
    static RobotWeather& Instance();
    std::string Update(bool online, bool idle, ClockFace* clock = nullptr);
    bool Configure(const std::string& json, std::string& response);

private:
    RobotWeather();
    void Fetch();

    std::mutex mutex_;
    int location_ = -2;
    int auto_grid_ = -1;
    int64_t locate_after_ = 0;
    bool online_ = false;
    std::string city_, summary_;
    bool busy_ = false;
    int64_t next_ = 0, expires_ = 0;
    Sky current_;
    std::array<Sky, 13> forecast_{};
    int64_t base_hour_ = 0;
    uint32_t revision_ = 0;
};
