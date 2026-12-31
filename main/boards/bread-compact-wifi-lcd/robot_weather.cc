#include "robot_weather.h"

#include <esp_crt_bundle.h>
#include <esp_http_client.h>
#include <esp_timer.h>
#include <cJSON.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <nvs.h>

#include <cmath>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <memory>

#include "settings.h"

namespace {
constexpr int64_t kMinute = 60000000;
constexpr int kAutomatic = -2;
constexpr int kDisabled = -1;
using Json = std::unique_ptr<cJSON, decltype(&cJSON_Delete)>;

bool Integer(const cJSON* field, int low, int high) {
    return cJSON_IsNumber(field) && field->valuedouble >= low && field->valuedouble <= high &&
           field->valuedouble == field->valueint;
}

const char* Condition(int code) {
    if (code == 0)
        return "晴";
    if (code <= 2)
        return "多云";
    if (code == 3)
        return "阴";
    if (code == 45 || code == 48)
        return "雾";
    if (code >= 95)
        return "雷雨";
    if ((code >= 71 && code <= 77) || code == 85 || code == 86)
        return "雪";
    if (code >= 51 && code <= 82)
        return "雨";
    return "气温";
}

Sky ReadSky(const cJSON* data, int index = -1) {
    auto field = [&](const char* key) {
        auto* node = cJSON_GetObjectItemCaseSensitive(data, key);
        return index < 0 ? node : cJSON_GetArrayItem(node, index);
    };
    auto* t = field("temperature_2m");
    auto* code = field("weather_code");
    auto* day = field("is_day");
    if (!Integer(code, 0, 99) || !cJSON_IsNumber(t) || !std::isfinite(t->valuedouble) ||
        t->valuedouble < -100 || t->valuedouble > 70)
        return {};
    return {static_cast<int16_t>(std::lround(t->valuedouble)), static_cast<int16_t>(code->valueint),
            !Integer(day, 0, 1) || day->valueint != 0};
}

std::string Parse(const std::string& body, Sky* now = nullptr, ForecastCache* hours = nullptr) {
    Json root(cJSON_Parse(body.c_str()), cJSON_Delete);
    Sky current = ReadSky(cJSON_GetObjectItemCaseSensitive(root.get(), "current"));
    if (current.code < 0)
        return {};
    if (now)
        *now = current;
    if (hours) {
        auto* hourly = cJSON_GetObjectItemCaseSensitive(root.get(), "hourly");
        for (size_t i = 0; i < hours->size(); ++i)
            (*hours)[i] = ReadSky(hourly, i);
    }
    return std::string(Condition(current.code)) + "  " + std::to_string(current.temp) + "°C";
}

void FillHours(const ForecastCache& forecast, int shift, ClockFace& clock) {
    for (int i = 0; i < ClockFace::kHours; ++i) {
        const int slot = shift + i;
        clock.hourly[i] =
            slot >= 0 && slot < static_cast<int>(forecast.size()) ? forecast[slot] : Sky{};
    }
}

std::string Get(const char* url) {
    std::string body;
    esp_http_client_config_t config{};
    config.url = url;
    config.timeout_ms = 6000;
    config.disable_auto_redirect = true;
    config.crt_bundle_attach = esp_crt_bundle_attach;
    config.user_data = &body;
    config.event_handler = [](esp_http_client_event_t* event) -> esp_err_t {
        if (event->event_id == HTTP_EVENT_ON_DATA) {
            auto& text = *static_cast<std::string*>(event->user_data);
            if (event->data_len < 0 || text.size() + event->data_len > 3072)
                return ESP_ERR_INVALID_SIZE;
            text.append(static_cast<const char*>(event->data), event->data_len);
        }
        return ESP_OK;
    };
    auto client = esp_http_client_init(&config);
    if (!client)
        return {};
    const bool ok =
        esp_http_client_perform(client) == ESP_OK && esp_http_client_get_status_code(client) == 200;
    esp_http_client_cleanup(client);
    return ok ? body : std::string{};
}

std::string Download(int location, Sky& now, ForecastCache& hours) {
    char url[224];
    std::snprintf(url, sizeof(url),
                  "https://api.open-meteo.com/v1/forecast?latitude=%.1f&longitude=%.1f"
                  "&current=temperature_2m,weather_code,is_day"
                  "&hourly=temperature_2m,weather_code,is_day&forecast_hours=%zu",
                  (location / 3601 - 900) / 10.0, (location % 3601 - 1800) / 10.0, hours.size());
    return Parse(Get(url), &now, &hours);
}

bool ValidCity(const std::string& name) {
    return !name.empty() && name.size() <= 48 && name.find_first_of("\r\n\t") == std::string::npos;
}

int Locate(std::string& name) {
    // The service infers the public egress IP. No local SSID, device ID or GPS is sent.
    auto body = Get("https://ipwho.is/?fields=success,city,latitude,longitude&lang=zh-CN");
    Json root(cJSON_Parse(body.c_str()), cJSON_Delete);
    auto* lat = cJSON_GetObjectItemCaseSensitive(root.get(), "latitude");
    auto* lon = cJSON_GetObjectItemCaseSensitive(root.get(), "longitude");
    auto* city = cJSON_GetObjectItemCaseSensitive(root.get(), "city");
    if (!cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(root.get(), "success")) ||
        !cJSON_IsNumber(lat) || !cJSON_IsNumber(lon) || !std::isfinite(lat->valuedouble) ||
        !std::isfinite(lon->valuedouble) || std::abs(lat->valuedouble) > 90 ||
        std::abs(lon->valuedouble) > 180)
        return -1;
    name = cJSON_IsString(city) && ValidCity(city->valuestring) ? city->valuestring : "本地";
    return (std::lround(lat->valuedouble * 10) + 900) * 3601 + std::lround(lon->valuedouble * 10) +
           1800;
}
}  // namespace

RobotWeather& RobotWeather::Instance() {
    static RobotWeather weather;
    return weather;
}

RobotWeather::RobotWeather() {
    Settings settings("robot_weather");
    const int saved = settings.GetInt("grid", kAutomatic);
    if (saved == kDisabled)
        location_ = kDisabled;
    if (saved >= 0 && saved < 1801 * 3601) {
        location_ = saved;
        city_ = settings.GetString("city");
    }
}

bool RobotWeather::Configure(const std::string& json, std::string& response) {
    Json request(cJSON_ParseWithOpts(json.c_str(), nullptr, true), cJSON_Delete);
    auto* action = cJSON_GetObjectItemCaseSensitive(request.get(), "action");
    if (!cJSON_IsString(action))
        return false;
    std::string op = action->valuestring;
    std::lock_guard lock(mutex_);
    if (op == "set" || op == "clear" || op == "auto") {
        int grid = op == "auto" ? kAutomatic : kDisabled;
        std::string name;
        if (op == "set") {
            if (!cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(request.get(), "open_meteo")))
                return false;
            auto* lat = cJSON_GetObjectItemCaseSensitive(request.get(), "lat10");
            auto* lon = cJSON_GetObjectItemCaseSensitive(request.get(), "lon10");
            auto* city = cJSON_GetObjectItemCaseSensitive(request.get(), "city");
            if (!Integer(lat, -900, 900) || !Integer(lon, -1800, 1800) || !cJSON_IsString(city))
                return false;
            name = city->valuestring;
            if (!ValidCity(name))
                return false;
            grid = (lat->valueint + 900) * 3601 + lon->valueint + 1800;
        }
        if (grid != location_ || name != city_) {
            nvs_handle_t handle;
            if (nvs_open("robot_weather", NVS_READWRITE, &handle) != ESP_OK)
                return false;
            bool saved = nvs_set_i32(handle, "grid", grid) == ESP_OK &&
                         nvs_set_str(handle, "city", name.c_str()) == ESP_OK &&
                         nvs_commit(handle) == ESP_OK;
            nvs_close(handle);
            if (!saved)
                return false;
            ++revision_;
            location_ = grid;
            auto_grid_ = -1;
            locate_after_ = 0;
            city_ = name;
            summary_.clear();
            next_ = expires_ = 0;
        }
    } else if (op != "status") {
        return false;
    }
    Json info(cJSON_CreateObject(), cJSON_Delete);
    const char* mode = location_ == kAutomatic ? "auto" : location_ == kDisabled ? "off" : "fixed";
    cJSON_AddStringToObject(info.get(), "mode", mode);
    cJSON_AddStringToObject(info.get(), "city", city_.c_str());
    cJSON_AddStringToObject(info.get(), "weather", summary_.c_str());
    cJSON_AddBoolToObject(info.get(), "waiting", !next_ || busy_);
    auto* text = cJSON_PrintUnformatted(info.get());
    if (!text)
        return false;
    response = text;
    cJSON_free(text);
    return true;
}

std::string RobotWeather::Update(bool online, bool idle, ClockFace* clock) {
    std::unique_lock lock(mutex_, std::try_to_lock);
    if (!lock || location_ == kDisabled)
        return {};
    const auto now = esp_timer_get_time();
    if (online_ && !online && location_ == kAutomatic) {
        ++revision_;
        auto_grid_ = -1;
        city_.clear();
        summary_.clear();
        next_ = locate_after_ = 0;
    }
    online_ = online;
    if (!online)
        return {};
    if (now >= expires_)
        summary_.clear();
    if (idle && !busy_ && now >= next_) {
        busy_ = true;
        auto task = [](void* context) {
            static_cast<RobotWeather*>(context)->Fetch();
            vTaskDelete(nullptr);
        };
        if (xTaskCreate(task, "lcd_weather", 8192, this, 2, nullptr) != pdPASS) {
            busy_ = false;
            next_ = now + 5 * kMinute;
        }
    }
    if (clock && !summary_.empty()) {
        clock->now = current_;
        const int shift = static_cast<int>(std::time(nullptr) / 3600 - base_hour_);
        FillHours(forecast_, shift, *clock);
    }
    return summary_.empty() ? std::string{} : city_ + "  " + summary_;
}

void RobotWeather::Fetch() {
    std::unique_lock lock(mutex_);
    const auto revision = revision_;
    const bool automatic = location_ == kAutomatic;
    int location = automatic ? auto_grid_ : location_;
    const bool locate = automatic && esp_timer_get_time() >= locate_after_;
    const bool online = online_;
    lock.unlock();
    if (locate && online) {
        std::string city;
        int grid = Locate(city);
        lock.lock();
        if (revision != revision_) {
            busy_ = false;
            return;
        }
        if (grid >= 0) {
            if (grid != auto_grid_)
                summary_.clear();
            location = auto_grid_ = grid;
            city_ = city;
            locate_after_ = esp_timer_get_time() + 360 * kMinute;
        }
        lock.unlock();
    }
    Sky current;
    ForecastCache forecast{};
    const auto hour = std::time(nullptr) / 3600;
    const auto result =
        !online || location < 0 ? std::string{} : Download(location, current, forecast);
    lock.lock();
    busy_ = false;
    if (revision != revision_)
        return;
    const auto now = esp_timer_get_time();
    if (!result.empty()) {
        summary_ = result;
        current_ = current;
        forecast_ = forecast;
        base_hour_ = hour;
        expires_ = now + 60 * kMinute;
    }
    next_ = now + (result.empty() ? 5 : 30) * kMinute;
}
