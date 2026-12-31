// Exercise the board's actual weather worker with local responses and a simulated NVS/clock.
#ifdef NDEBUG
#undef NDEBUG
#endif
#include <cassert>
#include <cstdint>
#include <string>
#include <vector>

namespace {
using esp_err_t = int;
using nvs_handle_t = int;
constexpr int ESP_OK = 0, ESP_ERR_INVALID_SIZE = 1, NVS_READWRITE = 1;
constexpr int pdPASS = 1, HTTP_EVENT_ON_DATA = 2, esp_crt_bundle_attach = 3;
int64_t now = 1;
int stored = -2;
std::string city;
int64_t esp_timer_get_time() { return now; }
struct Settings {
    explicit Settings(const char*) {}
    int GetInt(const char*, int) { return stored; }
    std::string GetString(const char*) { return city; }
};
int nvs_open(const char*, int, int* handle) {
    *handle = 1;
    return ESP_OK;
}
int nvs_set_i32(int, const char*, int value) {
    stored = value;
    return ESP_OK;
}
int nvs_set_str(int, const char*, const char* text) {
    city = text;
    return ESP_OK;
}
int nvs_commit(int) { return ESP_OK; }
void nvs_close(int) {}

void (*task)(void*);
void* arg;
int xTaskCreate(void (*work)(void*), const char*, int, void* context, int, void*) {
    assert(!task);
    task = work;
    arg = context;
    return pdPASS;
}
void vTaskDelete(void*) {}
void Run() {
    assert(task);
    task(arg);
    task = nullptr;
}

struct esp_http_client_event_t {
    int event_id;
    void* user_data;
    int data_len;
    const char* data;
};
struct esp_http_client_config_t {
    const char* url;
    int timeout_ms, crt_bundle_attach;
    bool disable_auto_redirect;
    void* user_data;
    int (*event_handler)(esp_http_client_event_t*);
};
std::vector<std::string> urls;
std::string place = R"({"success":true,"city":"Demo","latitude":12.345,"longitude":-45.678})";
std::string forecast = R"({"current":{"temperature_2m":-3.7,"weather_code":73}})";
auto esp_http_client_init(esp_http_client_config_t* c) { return c; }
int esp_http_client_perform(esp_http_client_config_t* c) {
    assert(c->disable_auto_redirect && c->crt_bundle_attach && c->timeout_ms);
    urls.emplace_back(c->url);
    const auto& body = urls.back().starts_with("https://ipwho.is/") ? place : forecast;
    for (size_t offset = 0; offset < body.size(); offset += 7) {
        const auto part = body.substr(offset, 7);
        esp_http_client_event_t event{HTTP_EVENT_ON_DATA, c->user_data,
                                      static_cast<int>(part.size()), part.data()};
        const int result = c->event_handler(&event);
        if (result != ESP_OK)
            return result;
    }
    return ESP_OK;
}
int esp_http_client_get_status_code(esp_http_client_config_t*) { return 200; }
void esp_http_client_cleanup(esp_http_client_config_t*) {}
}  // namespace

#include "robot_weather.cc"

int main() {
    auto& w = RobotWeather::Instance();
    std::string out;
    assert(w.Update(false, true).empty() && !task);
    assert(w.Update(true, false).empty() && !task);
    assert(w.Update(true, true).empty());
    Run();
    assert(urls.size() == 2 && urls[0].starts_with("https://ipwho.is/"));
    assert(urls[1].starts_with("https://api.open-meteo.com/"));
    assert(urls[1].find("latitude=12.3&longitude=-45.7&") != std::string::npos);
    assert(w.Update(true, true) == "Demo  雪  -4°C");
    assert(!task);
    now += 30 * kMinute;
    w.Update(true, true);
    Run();
    assert(urls.size() == 3 && urls[1] == urls[2]);
    assert(!w.Configure(R"({"action":"set","lat10":1,"lon10":2,"city":"X"})", out));
    assert(!w.Configure(R"({"action":"set","open_meteo":true,"lat10":901,"lon10":2,"city":"X"})",
                        out));
    assert(w.Configure(R"({"action":"set","open_meteo":true,"city":"X","lat10":-101,"lon10":531})",
                       out));
    assert(stored >= 0 && city == "X" && out.find("lat10") == std::string::npos);
    assert(w.Update(true, true).empty());
    forecast = R"({"current":{"temperature_2m":20.2,"weather_code":0}})";
    Run();
    assert(urls.size() == 4 &&
           urls.back().find("latitude=-10.1&longitude=53.1") != std::string::npos);
    assert(w.Update(true, true) == "X  晴  20°C");
    assert(w.Update(false, true).empty());
    assert(w.Configure(R"({"action":"clear"})", out));
    assert(stored == -1 && city.empty());
    assert(w.Update(true, true).empty() && !task);
    assert(w.Configure(R"({"action":"auto"})", out));
    assert(stored == -2);
    place = R"({"success":false})";
    w.Update(true, true);
    Run();
    assert(urls.size() == 5 && w.Update(true, true).empty() && !task);
    now += 5 * kMinute;
    w.Update(true, true);
    assert(task);
    assert(w.Configure(R"({"action":"clear"})", out));
    Run();
    assert(urls.size() == 5);
    assert(urls[1].find("hourly=temperature_2m,weather_code,is_day") != std::string::npos);
    assert(urls[1].find("forecast_hours=14") != std::string::npos);
    Sky current;
    ForecastCache hours{};
    const auto payload = R"({"current":{"temperature_2m":10.9,"weather_code":1,"is_day":0},
            "hourly":{"temperature_2m":[1,null,-4.7],"weather_code":[61,0,71],"is_day":[0,0,1]}})";
    assert(!Parse(payload, &current, &hours).empty());
    assert(current.temp == 11 && current.code == 1 && !current.day);
    assert(hours[0].code == 61 && !hours[0].day && hours[1].code == -1);
    assert(hours[2].code == 71 && hours[2].temp == -5 && hours[2].day);
    assert(hours[3].code == -1 && hours[12].code == -1);
    ClockFace face;
    face.hour = 22;
    FillHours(hours, 0, face);
    assert(face.hourly.size() == 13 && face.hourly[1].code == -1);
    for (int i = 0; i < 14; ++i)
        hours[i].temp = i;
    FillHours(hours, 0, face);
    for (int i = 0; i < 13; ++i) {
        assert(face.hourly[i].temp == i);
        assert(face.HourAt(i) == (22 + i) % 24);
    }
    face.hour = 23;
    FillHours(hours, 1, face);
    assert(face.hourly.front().temp == 1 && face.hourly.back().temp == 13);
    assert(face.HourAt(1) == 0 && face.HourAt(12) == 11);
    assert(Parse("invalid").empty());
    assert(Parse(R"({"current":{"temperature_2m":null,"weather_code":1}})").empty());
}
