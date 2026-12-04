#include "light_gateway_controller.h"

#include "application.h"
#include "board.h"
#include "mcp_server.h"
#include "settings.h"

#include <esp_log.h>
#include <esp_random.h>
#include <esp_timer.h>
#include <cJSON.h>
#include <freertos/task.h>

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <cstdio>
#include <ctime>
#include <new>
#include <string_view>
#include <utility>

namespace {

constexpr char kSettingsNamespace[] = "light_gateway";
constexpr char kDefaultBaseUrl[] = "http://192.168.1.195";
constexpr int kHttpTimeoutMs = 5000;
constexpr int kStatusWebConnectId = 4;
constexpr int64_t kConfigWindowUs = 60'000'000;
constexpr int kConfigAttempts = 5;
constexpr int64_t kControlSpacingUs = 260'000;
constexpr int64_t kResultWindowUs = 8'000'000;
constexpr int kResultPollIntervalMs = 400;
constexpr int kResultRequestTimeoutMs = 1200;
const char* TAG = "LightGateway";

class CriticalActionGuard {
public:
    CriticalActionGuard() { Application::GetInstance().BeginCriticalAction(); }
    ~CriticalActionGuard() { Application::GetInstance().EndCriticalAction(); }

    CriticalActionGuard(const CriticalActionGuard&) = delete;
    CriticalActionGuard& operator=(const CriticalActionGuard&) = delete;
};

std::string JsonString(cJSON* root) {
    char* text = cJSON_PrintUnformatted(root);
    if (text == nullptr) {
        return {};
    }
    std::string result(text);
    cJSON_free(text);
    return result;
}

std::string ResponseError(int status_code, const std::string& body) {
    if (status_code == 401 || status_code == 403) {
        return "网关拒绝鉴权，请在小智网页中更新局域网 API 密钥";
    }
    if (status_code == 429) {
        return "网关控制请求过于频繁，请稍后再试";
    }
    cJSON* root = cJSON_Parse(body.c_str());
    if (root != nullptr) {
        const cJSON* error = cJSON_GetObjectItem(root, "error");
        const cJSON* message = cJSON_GetObjectItem(root, "message");
        const char* detail = cJSON_IsString(error) ? error->valuestring
                             : cJSON_IsString(message) ? message->valuestring
                                                       : nullptr;
        if (detail != nullptr) {
            std::string result = "网关返回 HTTP " + std::to_string(status_code) + ": " + detail;
            cJSON_Delete(root);
            return result;
        }
        cJSON_Delete(root);
    }
    return "网关返回 HTTP " + std::to_string(status_code);
}

std::expected<std::string, std::string> SeasonalAirConditionerAction() {
    constexpr time_t kMinimumValidTime = 1704067200;  // 2024-01-01 00:00:00 UTC
    constexpr time_t kChinaUtcOffsetSeconds = 8 * 60 * 60;
    const time_t now = time(nullptr);
    if (now < kMinimumValidTime) {
        return std::unexpected("系统时间尚未同步，无法自动选择制冷或制热");
    }

    const time_t china_time = now + kChinaUtcOffsetSeconds;
    struct tm calendar = {};
    if (gmtime_r(&china_time, &calendar) == nullptr) {
        return std::unexpected("无法读取当前日期，不能自动选择空调模式");
    }
    const int month_day = (calendar.tm_mon + 1) * 100 + calendar.tm_mday;
    return month_day >= 430 && month_day <= 1031 ? "cool" : "heat";
}

}  // namespace

LightGatewayController& LightGatewayController::GetInstance() {
    static LightGatewayController instance;
    return instance;
}

LightGatewayController::LightGatewayController() {
    Settings settings(kSettingsNamespace, false);
    base_url_ = settings.GetString("base_url", kDefaultBaseUrl);
    token_ = settings.GetString("api_token");
    if (!IsValidBaseUrl(base_url_)) {
        base_url_ = kDefaultBaseUrl;
    }
    if (!token_.empty() && !IsValidToken(token_)) {
        token_.clear();
    }
}

bool LightGatewayController::IsValidBaseUrl(const std::string& value) {
    constexpr char kPrefix[] = "http://";
    if (value.size() <= sizeof(kPrefix) - 1 || value.size() > 96 ||
        value.compare(0, sizeof(kPrefix) - 1, kPrefix) != 0) {
        return false;
    }
    return std::all_of(value.begin() + sizeof(kPrefix) - 1, value.end(), [](unsigned char ch) {
        return std::isalnum(ch) || ch == '.' || ch == '-' || ch == ':';
    });
}

bool LightGatewayController::IsValidToken(const std::string& value) {
    return value.size() == 64 && std::all_of(value.begin(), value.end(), [](unsigned char ch) {
               return std::isxdigit(ch);
           });
}

std::string LightGatewayController::OpenConfigAuthorization() {
    char code[9];
    std::snprintf(code, sizeof(code), "%08lx", static_cast<unsigned long>(esp_random()));
    std::lock_guard<std::mutex> lock(mutex_);
    config_code_ = code;
    config_expires_us_ = esp_timer_get_time() + kConfigWindowUs;
    config_attempts_left_ = kConfigAttempts;
    return config_code_;
}

std::string LightGatewayController::GetPublicConfigJson() {
    std::lock_guard<std::mutex> lock(mutex_);
    cJSON* root = cJSON_CreateObject();
    if (root == nullptr) {
        return R"({"ok":false,"error":"out of memory"})";
    }
    cJSON_AddTrueToObject(root, "ok");
    cJSON_AddStringToObject(root, "base_url", base_url_.c_str());
    cJSON_AddBoolToObject(root, "token_configured", !token_.empty());
    std::string result = JsonString(root);
    cJSON_Delete(root);
    return result;
}

bool LightGatewayController::AuthorizeConfigUpdate(const std::string& code) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (config_attempts_left_ <= 0 || esp_timer_get_time() >= config_expires_us_) {
        return false;
    }
    --config_attempts_left_;
    if (code != config_code_) {
        return false;
    }
    config_code_.clear();
    config_attempts_left_ = 0;
    return true;
}

std::expected<void, std::string> LightGatewayController::UpdateConfig(
    const std::string& base_url, const std::string& token, bool clear_token) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!IsValidBaseUrl(base_url)) {
        return std::unexpected("网关地址必须是 http:// 开头的局域网主机地址，且不能包含路径");
    }
    if (!token.empty() && !IsValidToken(token)) {
        return std::unexpected("API 密钥必须是网关生成的 64 位十六进制字符串");
    }
    if (base_url != base_url_) {
        if (clear_token || token.empty()) {
            return std::unexpected("更换网关地址时必须重新输入 API 密钥");
        }
        {
            // Commit removal first so a reset cannot associate the old key with the new address.
            Settings settings(kSettingsNamespace, true);
            settings.EraseKey("api_token");
        }
        {
            Settings settings(kSettingsNamespace, true);
            settings.SetString("base_url", base_url);
        }
    }
    Settings settings(kSettingsNamespace, true);
    base_url_ = base_url;
    if (clear_token) {
        settings.EraseKey("api_token");
        token_.clear();
    } else if (!token.empty()) {
        settings.SetString("api_token", token);
        token_ = token;
    }
    ESP_LOGI(TAG, "Gateway configuration updated: %s (token configured: %s)", base_url_.c_str(),
             token_.empty() ? "no" : "yes");
    return {};
}

LightGatewayController::Endpoint LightGatewayController::GetEndpoint() {
    std::lock_guard<std::mutex> lock(mutex_);
    return {base_url_, token_};
}

std::expected<std::string, std::string> LightGatewayController::Request(
    const Endpoint& endpoint, const std::string& method, const std::string& path, std::string body,
    int timeout_ms, int connection_id) {
    const auto& [base_url, token] = endpoint;
    if (token.empty()) {
        return std::unexpected("尚未配置网关 API 密钥，请打开小智网页的“网关设置”完成配置");
    }

    auto* network = Board::GetInstance().GetNetwork();
    if (network == nullptr) {
        return std::unexpected("小智网络尚未就绪");
    }
    auto http = network->CreateHttp(connection_id);
    if (http == nullptr) {
        return std::unexpected("无法创建网关 HTTP 连接");
    }
    http->SetTimeout(timeout_ms);
    http->SetHeader("Accept", "application/json");
    http->SetHeader("X-LightGW-Token", token);
    if (!body.empty()) {
        http->SetHeader("Content-Type", "application/json");
        http->SetContent(std::move(body));
    }

    const std::string url = base_url + path;
    auto opened = http->Open(method, url);
    if (!opened) {
        const std::string detail = opened.error().ToString();
        if (method == "POST") {
            return std::unexpected("无法确认网关是否收到指令，请先检查设备状态: " + detail);
        }
        return std::unexpected("无法连接局域网网关 " + base_url + ": " + detail);
    }
    auto status = http->GetStatusCode();
    if (!status) {
        http->Close();
        const std::string detail = status.error().ToString();
        if (method == "POST") {
            return std::unexpected("无法确认网关是否收到指令，请先检查设备状态: " + detail);
        }
        return std::unexpected("读取网关 HTTP 状态失败: " + detail);
    }
    std::string response = http->ReadAll();
    http->Close();
    if (*status < 200 || *status >= 300) {
        return std::unexpected(ResponseError(*status, response));
    }
    CJsonUniquePtr root(cJSON_Parse(response.c_str()));
    if (!cJSON_IsObject(root.get()) ||
        !cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(root.get(), "ok"))) {
        if (method == "POST") {
            return std::unexpected("控制响应无效，无法确认指令是否已提交，请先检查设备状态");
        }
        return std::unexpected("网关返回了无效或失败的 API 响应");
    }
    return response;
}

std::expected<std::string, std::string> LightGatewayController::Control(
    const std::string& target, const std::string& action) {
    CriticalActionGuard critical_action;
    const bool light_target = target == "exit" || target == "planning" || target == "meeting" ||
                              target == "all_lights";
    const bool aircon_target = target == "ac1" || target == "ac2" || target == "ac_group";
    const bool valid_light_action = light_target && (action == "on" || action == "off");
    const bool valid_aircon_action =
        aircon_target && (action == "off" ||
                          (target == "ac_group" &&
                           (action == "on" || action == "cool" || action == "heat")));
    if (!valid_light_action && !valid_aircon_action) {
        return std::unexpected(
            "不支持的目标或动作；空调单机只支持 off，空调组支持 on/off/cool/heat");
    }

    std::string effective_action = action;
    if (target == "ac_group" && action == "on") {
        auto seasonal_action = SeasonalAirConditionerAction();
        if (!seasonal_action) {
            return std::unexpected(seasonal_action.error());
        }
        effective_action = std::move(*seasonal_action);
    }

    cJSON* root = cJSON_CreateObject();
    if (root == nullptr) {
        return std::unexpected("无法创建控制请求");
    }
    cJSON_AddStringToObject(root, "target", target.c_str());
    cJSON_AddStringToObject(root, "action", effective_action.c_str());
    std::string body = JsonString(root);
    cJSON_Delete(root);
    if (body.empty()) {
        return std::unexpected("无法序列化控制请求");
    }
    const auto endpoint = GetEndpoint();
    const int64_t wait_us = kControlSpacingUs - (esp_timer_get_time() - last_control_us_);
    if (last_control_us_ != 0 && wait_us > 0) {
        vTaskDelay(pdMS_TO_TICKS((wait_us + 999) / 1000) + 1);
    }
    auto accepted = Request(endpoint, "POST", "/api/v1/control", std::move(body));
    last_control_us_ = esp_timer_get_time();
    if (!accepted) {
        return std::unexpected(accepted.error());
    }

    CJsonUniquePtr submitted(cJSON_Parse(accepted->c_str()));
    const auto* id = cJSON_GetObjectItemCaseSensitive(submitted.get(), "command_id");
    if (!cJSON_IsNumber(id) || id->valueint <= 0 || id->valuedouble != id->valueint) {
        return std::unexpected("无法确认网关是否已接受指令：命令编号无效，请勿直接重发");
    }
    const int command_id = id->valueint;
    const auto deadline = esp_timer_get_time() + kResultWindowUs;
    while (true) {
        vTaskDelay(pdMS_TO_TICKS(kResultPollIntervalMs));
        const auto remaining_ms = (deadline - esp_timer_get_time()) / 1000;
        if (remaining_ms <= 0) {
            break;
        }
        auto result = GetCommandResult(endpoint, command_id,
                                       std::min<int64_t>(remaining_ms, kResultRequestTimeoutMs));
        if (!result) {
            continue;
        }
        CJsonUniquePtr reply(cJSON_Parse(result->c_str()));
        const auto* reply_id = cJSON_GetObjectItemCaseSensitive(reply.get(), "command_id");
        const auto* status = cJSON_GetObjectItemCaseSensitive(reply.get(), "status");
        if (!cJSON_IsNumber(reply_id) || reply_id->valuedouble != command_id ||
            !cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(reply.get(), "terminal")) ||
            !cJSON_IsString(status)) {
            continue;
        }
        const std::string_view value(status->valuestring);
        if (value == "CONFIRMED" || value == "SENT" || value == "FAILED") {
            return result;
        }
    }
    cJSON_AddFalseToObject(submitted.get(), "terminal");
    cJSON_AddStringToObject(submitted.get(), "detail", "已提交，尚未确认");
    auto pending = JsonString(submitted.get());
    return pending.empty() ? std::move(*accepted) : std::move(pending);
}

std::expected<std::string, std::string> LightGatewayController::GetStatus() {
    return Request(GetEndpoint(), "GET", "/api/v1/status", {}, kHttpTimeoutMs, kStatusWebConnectId);
}

std::expected<std::string, std::string> LightGatewayController::GetCommandResult(
    const Endpoint& endpoint, int command_id, int timeout_ms) {
    if (command_id <= 0) {
        return std::unexpected("command_id 必须是正整数");
    }
    return Request(endpoint, "GET", "/api/v1/control/result?id=" + std::to_string(command_id), {},
                   timeout_ms);
}

void LightGatewayController::RunWorker(void* queue) {
    auto work_queue = static_cast<QueueHandle_t>(queue);
    for (;;) {
        std::function<void()>* work = nullptr;
        if (xQueueReceive(work_queue, &work, portMAX_DELAY) == pdPASS) {
            std::unique_ptr<std::function<void()>> job(work);
            (*job)();
        }
    }
}

void LightGatewayController::RegisterTools() {
    if (tools_registered_) {
        return;
    }
    work_queue_ = xQueueCreate(2, sizeof(std::function<void()>*));
    if (work_queue_ == nullptr) {
        ESP_LOGE(TAG, "Failed to create gateway tool queue");
        return;
    }
    if (xTaskCreate(RunWorker, "light_gateway", 6144, work_queue_, 3, nullptr) != pdPASS) {
        vQueueDelete(work_queue_);
        work_queue_ = nullptr;
        ESP_LOGE(TAG, "Failed to create gateway tool worker");
        return;
    }
    tools_registered_ = true;
    const ToolExecutor executor = [this](std::function<void()> work) {
        auto* job = new (std::nothrow) std::function<void()>(std::move(work));
        if (job == nullptr || xQueueSend(work_queue_, &job, 0) != pdPASS) {
            delete job;
            return false;
        }
        return true;
    };
    auto& server = McpServer::GetInstance();

    server.AddTool(
        "self.office_lights.control",
        "Control office Zigbee lights through the trusted LAN gateway. target must be exit "
        "(出口), planning (企划), meeting (会议室), or all_lights; action must be on or off. "
        "For a generic request such as 开灯 or 关灯 with no named area, always use all_lights. "
        "PENDING means submitted but unconfirmed. Only CONFIRMED verifies the light changed. "
        "If submission is uncertain, check status before retrying.",
        PropertyList({Property("target", kPropertyTypeString).SetMaxLength(24),
                      Property("action", kPropertyTypeString).SetMaxLength(8)}),
        [this](const PropertyList& properties) -> ToolResult {
            auto result = Control(properties["target"].value<std::string>(),
                                  properties["action"].value<std::string>());
            if (!result) {
                return std::unexpected(result.error());
            }
            return std::move(*result);
        },
        executor);

    server.AddTool(
        "self.office_air_conditioner.control",
        "Control office air conditioners through the LAN infrared gateway. target may be ac1, "
        "ac2, or ac_group. Generic 开空调 means ac_group/on and generic 关空调 means "
        "ac_group/off. For ac_group, on automatically selects cool from April 30 through "
        "October 31 inclusive by China Standard Time, and heat on all other dates. Explicit "
        "cool or heat requests override the automatic rule. ac1/ac2 only support off. SENT "
        "means the IR code was transmitted; it does not prove the air conditioner state. "
        "PENDING means submitted but unconfirmed. Do not repeat an uncertain submission.",
        PropertyList({Property("target", kPropertyTypeString).SetMaxLength(24),
                      Property("action", kPropertyTypeString).SetMaxLength(8)}),
        [this](const PropertyList& properties) -> ToolResult {
            auto result = Control(properties["target"].value<std::string>(),
                                  properties["action"].value<std::string>());
            if (!result) {
                return std::unexpected(result.error());
            }
            return std::move(*result);
        },
        executor);

    server.AddTool(
        "self.office.get_status",
        "Get trustworthy office light states and available BH1750 illuminance and SHT31 "
        "temperature/humidity readings from the LAN gateway. Treat valid=false as unknown and "
        "do not reuse stale values.",
        PropertyList(),
        [this](const PropertyList&) -> ToolResult {
            auto result = Request(GetEndpoint(), "GET", "/api/v1/status");
            if (!result) {
                return std::unexpected(result.error());
            }
            return std::move(*result);
        },
        executor);

    server.AddTool(
        "self.office.get_command_result",
        "Query a previously submitted gateway command by command_id. PENDING is not success; "
        "CONFIRMED proves fresh Zigbee feedback; SENT only proves infrared transmission; FAILED "
        "is failure.",
        PropertyList({Property("command_id", kPropertyTypeInteger, 1, INT32_MAX)}),
        [this](const PropertyList& properties) -> ToolResult {
            auto result = GetCommandResult(GetEndpoint(), properties["command_id"].value<int>(),
                                           kHttpTimeoutMs);
            if (!result) {
                return std::unexpected(result.error());
            }
            return std::move(*result);
        },
        executor);
}
