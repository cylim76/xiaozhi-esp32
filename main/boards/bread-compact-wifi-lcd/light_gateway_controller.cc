#include "light_gateway_controller.h"

#include "board.h"
#include "mcp_server.h"
#include "settings.h"

#include <cJSON.h>
#include <esp_log.h>

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <ctime>
#include <utility>

namespace {

constexpr char kSettingsNamespace[] = "light_gateway";
constexpr char kDefaultBaseUrl[] = "http://192.168.1.195";
constexpr int kHttpTimeoutMs = 5000;
constexpr int kHttpConnectId = 3;
const char* TAG = "LightGateway";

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

std::expected<void, std::string> LightGatewayController::UpdateConfig(
    const std::string& base_url, const std::string& token, bool clear_token) {
    if (!IsValidBaseUrl(base_url)) {
        return std::unexpected("网关地址必须是 http:// 开头的局域网主机地址，且不能包含路径");
    }
    if (!token.empty() && !IsValidToken(token)) {
        return std::unexpected("API 密钥必须是网关生成的 64 位十六进制字符串");
    }

    std::lock_guard<std::mutex> lock(mutex_);
    Settings settings(kSettingsNamespace, true);
    settings.SetString("base_url", base_url);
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

std::expected<std::string, std::string> LightGatewayController::Request(
    const std::string& method, const std::string& path, std::string body) {
    std::string base_url;
    std::string token;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        base_url = base_url_;
        token = token_;
    }
    if (token.empty()) {
        return std::unexpected("尚未配置网关 API 密钥，请打开小智网页的“网关设置”完成配置");
    }

    auto* network = Board::GetInstance().GetNetwork();
    if (network == nullptr) {
        return std::unexpected("小智网络尚未就绪");
    }
    auto http = network->CreateHttp(kHttpConnectId);
    if (http == nullptr) {
        return std::unexpected("无法创建网关 HTTP 连接");
    }
    http->SetTimeout(kHttpTimeoutMs);
    http->SetHeader("Accept", "application/json");
    http->SetHeader("X-LightGW-Token", token);
    if (!body.empty()) {
        http->SetHeader("Content-Type", "application/json");
        http->SetContent(std::move(body));
    }

    const std::string url = base_url + path;
    auto opened = http->Open(method, url);
    if (!opened) {
        return std::unexpected("无法连接局域网网关 " + base_url + ": " +
                               opened.error().ToString());
    }
    auto status = http->GetStatusCode();
    if (!status) {
        http->Close();
        return std::unexpected("读取网关 HTTP 状态失败: " + status.error().ToString());
    }
    std::string response = http->ReadAll();
    http->Close();
    if (*status < 200 || *status >= 300) {
        return std::unexpected(ResponseError(*status, response));
    }
    cJSON* root = cJSON_Parse(response.c_str());
    if (root == nullptr) {
        return std::unexpected("网关返回了无效 JSON");
    }
    cJSON_Delete(root);
    return response;
}

std::expected<std::string, std::string> LightGatewayController::Control(
    const std::string& target, const std::string& action) {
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
    return Request("POST", "/api/v1/control", std::move(body));
}

std::expected<std::string, std::string> LightGatewayController::GetStatus() {
    return Request("GET", "/api/v1/status");
}

std::expected<std::string, std::string> LightGatewayController::GetCommandResult(int command_id) {
    if (command_id <= 0) {
        return std::unexpected("command_id 必须是正整数");
    }
    return Request("GET", "/api/v1/control/result?id=" + std::to_string(command_id));
}

void LightGatewayController::RegisterTools() {
    if (tools_registered_) {
        return;
    }
    tools_registered_ = true;
    auto& server = McpServer::GetInstance();

    server.AddTool(
        "self.office_lights.control",
        "Control office Zigbee lights through the trusted LAN gateway. target must be exit "
        "(出口), planning (企划), meeting (会议室), or all_lights; action must be on or off. "
        "For a generic request such as 开灯 or 关灯 with no named area, always use all_lights. "
        "A PENDING response only means submitted. Never claim the light changed until a later "
        "result is CONFIRMED.",
        PropertyList({Property("target", kPropertyTypeString).SetMaxLength(24),
                      Property("action", kPropertyTypeString).SetMaxLength(8)}),
        [this](const PropertyList& properties) -> ToolResult {
            auto result = Control(properties["target"].value<std::string>(),
                                  properties["action"].value<std::string>());
            if (!result) {
                return std::unexpected(result.error());
            }
            return std::move(*result);
        });

    server.AddTool(
        "self.office_air_conditioner.control",
        "Control office air conditioners through the LAN infrared gateway. target may be ac1, "
        "ac2, or ac_group. Generic 开空调 means ac_group/on and generic 关空调 means "
        "ac_group/off. For ac_group, on automatically selects cool from April 30 through "
        "October 31 inclusive by China Standard Time, and heat on all other dates. Explicit "
        "cool or heat requests override the automatic rule. ac1/ac2 only support off. SENT "
        "means the IR code was transmitted; it does not prove the air conditioner state.",
        PropertyList({Property("target", kPropertyTypeString).SetMaxLength(24),
                      Property("action", kPropertyTypeString).SetMaxLength(8)}),
        [this](const PropertyList& properties) -> ToolResult {
            auto result = Control(properties["target"].value<std::string>(),
                                  properties["action"].value<std::string>());
            if (!result) {
                return std::unexpected(result.error());
            }
            return std::move(*result);
        });

    server.AddTool(
        "self.office.get_status",
        "Get trustworthy office light states and available BH1750 illuminance and SHT31 "
        "temperature/humidity readings from the LAN gateway. Treat valid=false as unknown and "
        "do not reuse stale values.",
        PropertyList(), [this](const PropertyList&) -> ToolResult {
            auto result = GetStatus();
            if (!result) {
                return std::unexpected(result.error());
            }
            return std::move(*result);
        });

    server.AddTool(
        "self.office.get_command_result",
        "Query a previously submitted gateway command by command_id. PENDING is not success; "
        "CONFIRMED proves fresh Zigbee feedback; SENT only proves infrared transmission; FAILED "
        "is failure.",
        PropertyList({Property("command_id", kPropertyTypeInteger, 1, INT32_MAX)}),
        [this](const PropertyList& properties) -> ToolResult {
            auto result = GetCommandResult(properties["command_id"].value<int>());
            if (!result) {
                return std::unexpected(result.error());
            }
            return std::move(*result);
        });
}
