#pragma once

#include <cstdint>
#include <ctime>
#include <string>
#include <vector>

class RobotAgenda {
public:
    using Store = bool (*)(const char*);
    struct Event {
        int id = 0;
        std::string text;
        int clip = -1;
        int count = 0;
    };
    explicit RobotAgenda(Store store) : store_(store) {}
    bool Load(const std::string& json);
    std::string Request(const std::string& json, std::time_t now);
    Event Tick(std::time_t now, bool idle, bool audible);
    static bool InRange(int h, int a, int b) {
        return a <= b ? h >= a && h <= b : h >= a || h <= b;
    }

private:
    struct Item {
        int id = 0;
        std::string text, at, date, repeat;
        bool enabled = true, pending = false;
        int last = 0;
        int64_t later = 0;
    };
    std::vector<Item> items_;
    Store store_;
    int next_ = 1, start_ = 8, end_ = 21, announced_ = 0;
    bool enabled_ = false, bird_ = false;
    int64_t last_hour_ = -1;
    std::time_t retry_at_ = 0;
    std::string Encode(bool storage, std::time_t now = 0) const;
    bool Save() const;
};
