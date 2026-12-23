#include "robot_clock_service.h"

#include "application.h"
#include "mcp_server.h"
#include "settings.h"

#include <esp_log.h>
#include <cJSON.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <nvs.h>
#include <atomic>
#include <cstring>
#include <memory>
#include <mutex>

namespace robot_clock {
namespace {
std::mutex lock;
std::atomic<uint32_t> generation{0};
std::atomic<bool> playing{false};

bool Store(const char* json) {
    nvs_handle_t handle;
    if (nvs_open("robot_clock", NVS_READWRITE, &handle) != ESP_OK)
        return false;
    const bool ok = nvs_set_str(handle, "schedule", json) == ESP_OK && nvs_commit(handle) == ESP_OK;
    nvs_close(handle);
    if (!ok)
        ESP_LOGW("RobotClock", "Cannot save agenda");
    return ok;
}
struct Database {
    RobotAgenda agenda{Store};
    bool valid;
    Database() : valid(agenda.Load(Settings("robot_clock").GetString("schedule"))) {}
};
Database& Db() {
    static Database db;
    return db;
}

#if CONFIG_LCD_ST7789_240X320 && CONFIG_USE_DEFAULT_MESSAGE_STYLE
extern const uint8_t sounds[] asm("_binary_robot_clock_oggpack_start");
extern const uint8_t sounds_end[] asm("_binary_robot_clock_oggpack_end");
struct Cue {
    int clip, count;
    uint32_t token;
};
Cue cue{};
void Worker(void*) {
    const auto item = cue;
    uint32_t offsets[2]{};
    std::memcpy(offsets, sounds + 4 * item.clip, sizeof(offsets));
    auto& app = Application::GetInstance();
    if (offsets[0] < offsets[1] && offsets[1] <= static_cast<size_t>(sounds_end - sounds)) {
        auto active = [&] {
            return generation.load() == item.token && app.GetDeviceState() == kDeviceStateIdle;
        };
        const std::string_view clip(reinterpret_cast<const char*>(sounds + offsets[0]),
                                    offsets[1] - offsets[0]);
        for (int i = 0; i < item.count && active(); ++i) {
            if (!app.GetAudioService().IsPlaybackIdle())
                break;
            app.PlaySound(clip);
            for (int t = 0; t < 140 && active(); ++t) {
                vTaskDelay(pdMS_TO_TICKS(40));
                if (app.GetAudioService().IsPlaybackIdle())
                    break;
            }
        }
    }
    playing = false;
    vTaskDelete(nullptr);
}
#endif

std::string VoiceRequest(cJSON* request, bool list) {
    std::unique_ptr<cJSON, decltype(&cJSON_Delete)> root(request, cJSON_Delete);
    char* json = cJSON_PrintUnformatted(root.get());
    if (!json)
        return "内存不足，未执行";
    auto reply = Command(json);
    cJSON_free(json);
    if (list)
        return reply;
    std::unique_ptr<cJSON, decltype(&cJSON_Delete)> result(cJSON_Parse(reply.c_str()),
                                                           cJSON_Delete);
    if (!cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(result.get(), "ok")))
        return reply;
    const auto* op = cJSON_GetObjectItemCaseSensitive(root.get(), "action");
    if (cJSON_IsString(op) && std::strcmp(op->valuestring, "add") == 0) {
        auto* items = cJSON_GetObjectItemCaseSensitive(result.get(), "items");
        auto* saved = cJSON_GetArrayItem(items, cJSON_GetArraySize(items) - 1);
        char* entry = cJSON_PrintUnformatted(saved);
        if (entry) {
            std::string out = std::string("已保存 ") + entry;
            cJSON_free(entry);
            return out;
        }
    }
    return "操作已完成";
}
}  // namespace

void Stop() { ++generation; }

std::string Command(const std::string& json) {
    std::lock_guard guard(lock);
    auto& db = Db();
    if (!db.valid)
        return R"({"ok":false,"error":"已有提醒数据无法读取，请勿覆盖"})";
    auto reply = db.agenda.Request(json, std::time(nullptr));
    if (reply.empty())
        return R"({"ok":false,"error":"设备内存不足"})";
    return reply;
}

RobotAgenda::Event Tick(std::time_t now, bool idle, bool audible) {
    std::lock_guard guard(lock);
    auto& db = Db();
    if (!db.valid)
        return {};
    auto event = db.agenda.Tick(now, idle, audible);
#if CONFIG_LCD_ST7789_240X320 && CONFIG_USE_DEFAULT_MESSAGE_STYLE
    // Only one bounded sound job. Do not wait for the decoder from the application task.
    if (event.clip >= 0 && event.clip < 26 && !playing.exchange(true)) {
        cue = {event.clip, event.count, generation.load()};
        if (xTaskCreate(Worker, "clock_audio", 6144, nullptr, 2, nullptr) != pdPASS) {
            playing = false;
            ESP_LOGW("RobotClock", "Cannot start sound worker");
        }
    }
#endif
    return event;
}

void RegisterTools() {
#if CONFIG_LCD_ST7789_240X320 && CONFIG_USE_DEFAULT_MESSAGE_STYLE
    auto& server = McpServer::GetInstance();
    server.AddTool("self.reminder.add",
                   "仅在用户要求设置机器人本地提醒时使用。text 是提醒内容，最多30字。at "
                   "为设备本地24小时 HH:MM，"
                   "repeat 选 once、daily、weekdays(周一至周五)、weekends。一次性 date 可选 "
                   "today、tomorrow、YYYY-MM-DD，"
                   "不填取下次该时间。相对时间仅传 minutes 和 "
                   "text。只在返回已保存后确认具体时间。到时提示音加屏幕文字。",
                   PropertyList({Property("text", kPropertyTypeString),
                                 Property("at", kPropertyTypeString, std::string{}),
                                 Property("date", kPropertyTypeString, std::string{}),
                                 Property("repeat", kPropertyTypeString, std::string("once")),
                                 Property("minutes", kPropertyTypeInteger, 0, 0, 10080)}),
                   [](const PropertyList& p) -> ReturnValue {
                       auto* j = cJSON_CreateObject();
                       cJSON_AddStringToObject(j, "action", "add");
                       for (auto key : {"text", "at", "date", "repeat"})
                           cJSON_AddStringToObject(j, key, p[key].value<std::string>().c_str());
                       cJSON_AddNumberToObject(j, "minutes", p["minutes"].value<int>());
                       return VoiceRequest(j, false);
                   });
    server.AddTool("self.reminder.manage",
                   "管理机器人本地提醒。用户要求查询时用 status。取消用 delete，完成用 "
                   "done，推迟10分钟用 later。"
                   "操作必须按用户明确指定的提醒 "
                   "id，目标不明确先询问。仅在用户要求查阅或管理自己的提醒时调用。",
                   PropertyList({Property("action", kPropertyTypeString),
                                 Property("id", kPropertyTypeInteger, 0, 0, 2000000000)}),
                   [](const PropertyList& p) -> ReturnValue {
                       const auto& op = p["action"].value<std::string>();
                       if (op != "status" && op != "delete" && op != "done" && op != "later")
                           return std::string("不支持此操作");
                       auto* j = cJSON_CreateObject();
                       cJSON_AddStringToObject(j, "action", op.c_str());
                       cJSON_AddNumberToObject(j, "id", p["id"].value<int>());
                       return VoiceRequest(j, op == "status");
                   });
#endif
}
}  // namespace robot_clock
