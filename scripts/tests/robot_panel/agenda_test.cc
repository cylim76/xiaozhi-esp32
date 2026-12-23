#ifdef NDEBUG
#undef NDEBUG
#endif
#include <cassert>
#include <cstdio>
#include <ctime>
#include <string>
#include "robot_agenda.h"

namespace {
std::string saved;
bool ok = true;
bool Save(const char* s) {
    if (ok)
        saved = s;
    return ok;
}
std::time_t At(int h, int m, int s = 0, int d = 23) {
    std::tm tm{};
    tm.tm_year = 126;
    tm.tm_mon = 11;
    tm.tm_mday = d;
    tm.tm_hour = h;
    tm.tm_min = m;
    tm.tm_sec = s;
    tm.tm_isdst = -1;
    return std::mktime(&tm);
}
bool Success(const std::string& response) {
    return response.find("\"ok\":true") != std::string::npos;
}
}  // namespace

int main() {
    RobotAgenda a(Save);
    assert(a.Load(""));
    assert(!a.Load("broken"));
    auto t = At(8, 45, 32);
    assert(
        !Success(a.Request(R"({"action":"add","text":"Water","at":"12:00","repeat":"once"})", 0)));
    assert(
        !Success(a.Request(R"({"action":"add","text":"Water","at":"24:00","repeat":"daily"})", t)));
    assert(!Success(a.Request(
        R"({"action":"add","text":"Water","at":"12:00","date":"2027-02-29","repeat":"once"})", t)));
    assert(RobotAgenda::InRange(22, 22, 7) && RobotAgenda::InRange(7, 22, 7) &&
           !RobotAgenda::InRange(8, 22, 7));
    assert(RobotAgenda::InRange(12, 12, 12) && !RobotAgenda::InRange(11, 12, 12));
    assert(Success(
        a.Request(R"({"action":"chime","start":8,"end":21,"bird":true,"enabled":true})", t)));
    assert(!a.Tick(At(7, 0), true, true).count);
    assert(a.Tick(At(8, 0), true, true).count == 8);
    assert(a.Tick(At(8, 0, 1), true, true).count == 0);
    assert(a.Tick(At(12, 0), true, true).count == 12);
    assert(a.Tick(At(13, 0), true, true).count == 1);
    assert(a.Tick(At(14, 0), false, true).count == 0);
    assert(!a.Tick(At(14, 0, 3), true, true).count);
    assert(a.Tick(At(21, 0), true, true).count == 9);
    assert(!a.Tick(At(22, 0), true, true).count);
    assert(Success(
        a.Request(R"({"action":"chime","start":22,"end":10,"bird":false,"enabled":true})", t)));
    assert(a.Tick(At(0, 0), true, true).clip == 0);
    assert(a.Tick(At(10, 0), true, true).clip == 10);
    assert(Success(a.Request(R"({"action":"add","text":"喝水","minutes":10})", t)));
    RobotAgenda restored(Save);
    assert(restored.Load(saved));
    assert(restored.Tick(t + 599, true, true).id == 0);
    auto due = restored.Tick(t + 600, false, true);
    assert(due.id == 1 && due.clip == -1);
    assert(restored.Tick(t + 605, true, true).clip == 25);
    assert(restored.Tick(t + 610, true, true).clip == -1);
    assert(Success(restored.Request(R"({"action":"later","id":1})", t + 613)));
    assert(restored.Tick(t + 1212, true, true).id == 0);
    assert(restored.Tick(t + 1213, true, true).clip == 25);
    assert(Success(restored.Request(R"({"action":"done","id":1})", t + 1214)));
    assert(!restored.Tick(t + 1215, true, true).id);
    assert(Success(
        restored.Request(R"({"action":"add","text":"walk","at":"09:30","repeat":"weekdays"})", t)));
    assert(!Success(
        restored.Request(R"({"action":"add","text":"walk","at":"09:30","repeat":"weekdays"})", t)));
    assert(restored.Tick(At(9, 30), true, true).id == 2);
    assert(Success(restored.Request(R"({"action":"done","id":2})", At(9, 30, 1))));
    assert(!restored.Tick(At(9, 30, 2), true, true).id);
    assert(!restored.Tick(At(9, 30, 0, 26), true, true).id);
    assert(restored.Tick(At(9, 30, 0, 28), true, true).id == 2);
    ok = false;
    assert(!Success(restored.Request(R"({"action":"delete","id":2})", t)));
    assert(restored.Tick(At(9, 31, 0, 28), true, true).id == 2);
    ok = true;
    assert(Success(restored.Request(R"({"action":"delete","id":2})", t)));
    for (int i = 0; i < 8; ++i)
        assert(Success(restored.Request(
            "{\"action\":\"add\",\"text\":\"item" + std::to_string(i) + "\",\"minutes\":1}", t)));
    assert(!Success(restored.Request(R"({"action":"add","text":"extra","minutes":10})", t)));
    assert(a.Load(saved));
    std::puts(
        "PASS time ranges, one shot, weekday, sound, snooze, queue, restart and storage failure");
}
