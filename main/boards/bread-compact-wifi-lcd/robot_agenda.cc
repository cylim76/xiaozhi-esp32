#include "robot_agenda.h"
#include <cJSON.h>
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <memory>

namespace {
using Json = std::unique_ptr<cJSON, decltype(&cJSON_Delete)>;
constexpr size_t kLimit = 8;
const char* Field(const cJSON* j, const char* k) {
    auto* v = cJSON_GetObjectItemCaseSensitive(j, k);
    return cJSON_IsString(v) ? v->valuestring : "";
}
int Number(const cJSON* j, const char* k, int fallback = -1) {
    auto* v = cJSON_GetObjectItemCaseSensitive(j, k);
    return cJSON_IsNumber(v) && v->valuedouble == v->valueint ? v->valueint : fallback;
}
int Flag(const cJSON* j, const char* k) {
    auto* v = cJSON_GetObjectItemCaseSensitive(j, k);
    return cJSON_IsBool(v) ? int(cJSON_IsTrue(v)) : -1;
}
bool Local(std::time_t now, std::tm& tm) {
#ifdef _WIN32
    return localtime_s(&tm, &now) == 0 && tm.tm_year >= 125;
#else
    return localtime_r(&now, &tm) && tm.tm_year >= 125;
#endif
}
std::string Format(const std::tm& local, const char* f) {
    char buffer[32]{};
    std::strftime(buffer, sizeof(buffer), f, &local);
    return buffer;
}
bool Time(const std::string& s) {
    return s.size() == 5 && s[2] == ':' && s.substr(0, 2) <= "23" && s.substr(3) <= "59" &&
           s.find_first_not_of("0123456789") == 2 &&
           s.find_first_not_of("0123456789", 3) == std::string::npos;
}
bool Date(const std::string& s) {
    if (s.size() != 10 || s[4] != '-' || s[7] != '-' || s < "2025-01-01" || s > "2099-12-31")
        return false;
    int year, month, day;
    if (std::sscanf(s.c_str(), "%4d-%2d-%2d", &year, &month, &day) != 3)
        return false;
    std::tm local{};
    local.tm_year = year - 1900;
    local.tm_mon = month - 1;
    local.tm_mday = day;
    local.tm_hour = 12;
    local.tm_isdst = -1;
    return std::mktime(&local) > 0 && Format(local, "%Y-%m-%d") == s;
}
bool Valid(const std::string& text, const std::string& at, const std::string& date,
           const std::string& repeat) {
    if (text.empty() || text.size() > 90 || text.find_first_not_of(" ") == std::string::npos ||
        !Time(at))
        return false;
    size_t chars = 0;
    for (unsigned char c : text) {
        if (c < 0x20 || c == 127)
            return false;
        if ((c & 0xc0) != 0x80)
            ++chars;
    }
    if (chars > 30)
        return false;
    if (repeat == "once")
        return Date(date);
    return date.empty() && (repeat == "daily" || repeat == "weekdays" || repeat == "weekends");
}
std::string Error(const char* reason) {
    return std::string("{\"ok\":false,\"error\":\"") + reason + "\"}";
}
}  // namespace

bool RobotAgenda::Load(const std::string& json) {
    if (json.empty())
        return true;
    Json doc(cJSON_ParseWithOpts(json.c_str(), nullptr, true), cJSON_Delete);
    const auto* root = doc.get();
    auto* items = cJSON_GetObjectItemCaseSensitive(root, "items");
    if (Number(root, "version") != 1 || !cJSON_IsArray(items) ||
        cJSON_GetArraySize(items) > static_cast<int>(kLimit))
        return false;
    RobotAgenda candidate(store_);
    candidate.next_ = Number(root, "next");
    candidate.start_ = Number(root, "start");
    candidate.end_ = Number(root, "end");
    if (candidate.next_ < 1 || candidate.start_ < 0 || candidate.end_ < 0 ||
        candidate.start_ > 23 || candidate.end_ > 23 || Flag(root, "enabled") < 0 ||
        Flag(root, "bird") < 0)
        return false;
    candidate.enabled_ = Flag(root, "enabled");
    candidate.bird_ = Flag(root, "bird");
    const cJSON* obj;
    cJSON_ArrayForEach (obj, items) {
        Item i;
        i.id = Number(obj, "id");
        i.text = Field(obj, "text");
        i.at = Field(obj, "at");
        i.repeat = Field(obj, "repeat");
        i.date = Field(obj, "date");
        i.last = Number(obj, "last");
        auto* later = cJSON_GetObjectItemCaseSensitive(obj, "later");
        if (!cJSON_IsNumber(later) || !std::isfinite(later->valuedouble) ||
            later->valuedouble < 0 || later->valuedouble > 4102444800.0)
            return false;
        i.later = static_cast<int64_t>(later->valuedouble);
        if (i.id <= 0 || i.id >= candidate.next_ || i.last < 0 || i.later < 0 ||
            Flag(obj, "enabled") < 0 || Flag(obj, "pending") < 0 ||
            !Valid(i.text, i.at, i.date, i.repeat))
            return false;
        i.enabled = Flag(obj, "enabled");
        i.pending = Flag(obj, "pending");
        candidate.items_.push_back(std::move(i));
    }
    *this = std::move(candidate);
    return true;
}

std::string RobotAgenda::Encode(bool storage, std::time_t now) const {
    Json doc(cJSON_CreateObject(), cJSON_Delete);
    auto* root = doc.get();
    if (!root || !cJSON_AddBoolToObject(root, "enabled", enabled_) ||
        !cJSON_AddBoolToObject(root, "bird", bird_) ||
        !cJSON_AddNumberToObject(root, "start", start_) ||
        !cJSON_AddNumberToObject(root, "end", end_))
        return {};
    if (storage) {
        if (!cJSON_AddNumberToObject(root, "version", 1) ||
            !cJSON_AddNumberToObject(root, "next", next_))
            return {};
    } else {
        std::tm tm{};
        if (!cJSON_AddBoolToObject(root, "ok", true) ||
            !cJSON_AddStringToObject(root, "clock",
                                     Local(now, tm) ? Format(tm, "%Y-%m-%d %H:%M").c_str() : ""))
            return {};
    }
    auto* items = cJSON_AddArrayToObject(root, "items");
    if (!items)
        return {};
    for (const auto& i : items_) {
        auto* obj = cJSON_CreateObject();
        if (!obj || !cJSON_AddItemToArray(items, obj)) {
            cJSON_Delete(obj);
            return {};
        }
        if (!cJSON_AddNumberToObject(obj, "id", i.id) ||
            !cJSON_AddStringToObject(obj, "text", i.text.c_str()) ||
            !cJSON_AddStringToObject(obj, "at", i.at.c_str()) ||
            !cJSON_AddStringToObject(obj, "date", i.date.c_str()) ||
            !cJSON_AddStringToObject(obj, "repeat", i.repeat.c_str()) ||
            !cJSON_AddBoolToObject(obj, "enabled", i.enabled) ||
            !cJSON_AddBoolToObject(obj, "pending", i.pending) ||
            !cJSON_AddNumberToObject(obj, "later", i.later))
            return {};
        if (storage && !cJSON_AddNumberToObject(obj, "last", i.last))
            return {};
        if (!storage && i.later) {
            std::tm local{};
            if (Local(i.later, local))
                cJSON_AddStringToObject(obj, "resume", Format(local, "%H:%M").c_str());
        }
    }
    auto* s = cJSON_PrintUnformatted(root);
    if (!s)
        return {};
    std::string out(s);
    cJSON_free(s);
    return out;
}
bool RobotAgenda::Save() const {
    const auto json = Encode(true);
    return !json.empty() && json.size() <= 3000 && store_(json.c_str());
}

std::string RobotAgenda::Request(const std::string& json, std::time_t now) {
    if (json.empty() || json.size() > 512 || json[0] != '{' ||
        json.find('\0') != std::string::npos || json.find("\\u0000") != std::string::npos ||
        json.find_first_of("[{", 1) != std::string::npos)
        return Error("请求格式不正确");
    Json doc(cJSON_ParseWithOpts(json.c_str(), nullptr, true), cJSON_Delete);
    const auto* j = doc.get();
    const std::string op = Field(j, "action");
    if (op == "status")
        return Encode(false, now);
    std::tm local{};
    bool valid_clock = Local(now, local);
    RobotAgenda copy = *this;
    int id = Number(j, "id");
    auto& items = copy.items_;
    auto it = std::find_if(items.begin(), items.end(), [id](const Item& a) { return a.id == id; });
    if (op == "chime") {
        int start = Number(j, "start"), end = Number(j, "end");
        if (start < 0 || start > 23 || end < 0 || end > 23 || Flag(j, "enabled") < 0 ||
            Flag(j, "bird") < 0)
            return Error("需提供报时开关、声音和起止整点");
        copy.start_ = start;
        copy.end_ = end;
        copy.enabled_ = Flag(j, "enabled");
        copy.bird_ = Flag(j, "bird");
    } else if (op == "add" || op == "edit") {
        if (op == "edit" && it == items.end())
            return Error("没有这个提醒");
        if (!valid_clock)
            return Error("请等待机器人联网校时");
        Item i;
        i.text = Field(j, "text");
        i.at = Field(j, "at");
        i.date = Field(j, "date");
        i.repeat = Field(j, "repeat");
        const int minutes = Number(j, "minutes", 0);
        if (minutes > 0 && minutes <= 10080) {
            i.later = now + minutes * 60;
            if (!Local(i.later, local))
                return Error("时间无效");
            i.date = Format(local, "%Y-%m-%d");
            i.at = Format(local, "%H:%M");
            i.repeat = "once";
        } else if (minutes != 0)
            return Error("延时需为 1 到 10080 分钟");
        else if (i.repeat == "once" &&
                 (i.date == "today" || i.date == "tomorrow" || i.date.empty())) {
            if (i.date == "tomorrow" || (i.date.empty() && i.at <= Format(local, "%H:%M"))) {
                ++local.tm_mday;
                local.tm_isdst = -1;
                std::mktime(&local);
            }
            i.date = Format(local, "%Y-%m-%d");
        }
        if (!Valid(i.text, i.at, i.date, i.repeat))
            return Error("请核对日期、时间、重复方式，内容限30字");
        Local(now, local);
        if (i.repeat == "once" && i.date + " " + i.at <= Format(local, "%Y-%m-%d %H:%M"))
            return Error("请设置未来的时间");
        for (const auto& old : items) {
            if (op == "edit" && id == old.id)
                continue;
            if (old.text == i.text && old.at == i.at && old.date == i.date &&
                old.repeat == i.repeat)
                return Error("已有相同提醒，请查看列表");
        }
        if (op == "add") {
            if (copy.next_ >= 2000000000)
                return Error("提醒编号已满");
            if (items.size() >= kLimit)
                return Error("已满8条，请先删除不再使用的提醒");
            i.id = copy.next_++;
            items.push_back(std::move(i));
        } else {
            i.id = it->id;
            *it = std::move(i);
        }
    } else {
        if (it == items.end())
            return Error("没有这个提醒");
        if (op == "delete")
            items.erase(it);
        else if (op == "toggle" && Flag(j, "enabled") >= 0) {
            it->enabled = Flag(j, "enabled");
            it->pending = false;
            it->later = 0;
            if (it->enabled && it->repeat == "once" && valid_clock &&
                it->date + " " + it->at <= Format(local, "%Y-%m-%d %H:%M"))
                return Error("此提醒已经过期，请编辑时间");
        } else if (op == "done" || op == "later") {
            if (!it->pending)
                return Error("提醒状态已变化");
            if (op == "later") {
                if (!valid_clock)
                    return Error("请等待校时");
                it->pending = false;
                it->later = static_cast<int64_t>(now) + 600;
                copy.announced_ = 0;
            } else if (it->repeat == "once")
                items.erase(it);
            else {
                it->pending = false;
                it->later = 0;
            }
        } else
            return Error("操作无效");
    }
    if (copy.Encode(true) != Encode(true) && !copy.Save())
        return Error("未保存，请检查设备存储空间");
    *this = std::move(copy);
    return Encode(false, now);
}

RobotAgenda::Event RobotAgenda::Tick(std::time_t now, bool idle, bool audible) {
    Event event;
    std::tm tm{};
    if (!Local(now, tm))
        return event;
    const int day = (tm.tm_year + 1900) * 10000 + (tm.tm_mon + 1) * 100 + tm.tm_mday;
    const int64_t hour = now / 3600;
    const bool chime = last_hour_ != hour && tm.tm_min == 0 && tm.tm_sec < 6 && enabled_ &&
                       InRange(tm.tm_hour, start_, end_);
    last_hour_ = hour;
    const auto at = Format(tm, "%H:%M");
    const auto today = Format(tm, "%Y-%m-%d");
    const bool weekday = tm.tm_wday > 0 && tm.tm_wday < 6;
    bool changed = false;
    for (auto& i : items_) {
        if (!i.enabled || i.pending)
            continue;
        bool due = i.later > 0 && now >= i.later;
        if (i.later == 0 && i.last != day) {
            if (i.repeat == "once") {
                if (i.date < today || (i.date == today && i.at < at)) {
                    // Show a missed one-time task as disabled rather than announcing it late.
                    i.enabled = false;
                    changed = true;
                    continue;
                }
                due = i.date == today && i.at == at;
            } else if (i.at == at) {
                due = i.repeat == "daily" || (i.repeat == "weekdays" && weekday) ||
                      (i.repeat == "weekends" && !weekday);
            }
        }
        if (due) {
            if (!i.later)
                i.last = day;
            i.later = 0;
            i.pending = true;
            changed = true;
        }
    }
    if (changed || (retry_at_ && now >= retry_at_))
        retry_at_ = Save() ? 0 : now + 60;
    auto it = std::find_if(items_.begin(), items_.end(),
                           [](const Item& i) { return i.enabled && i.pending; });
    if (it != items_.end()) {
        event.id = it->id;
        event.text = it->text;
        if (idle && announced_ != it->id) {
            announced_ = it->id;
            if (audible) {
                event.clip = 25;
                event.count = 1;
            }
        }
    } else {
        announced_ = 0;
        if (chime && idle && audible) {
            event.clip = bird_ ? 24 : tm.tm_hour;
            event.count = bird_ ? (tm.tm_hour % 12 ? tm.tm_hour % 12 : 12) : 1;
        }
    }
    return event;
}
