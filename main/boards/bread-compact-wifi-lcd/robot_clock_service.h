#pragma once

#include "robot_agenda.h"

namespace robot_clock {
std::string Command(const std::string& json);
RobotAgenda::Event Tick(std::time_t now, bool idle, bool audible);
void Stop();
void RegisterTools();
}  // namespace robot_clock
