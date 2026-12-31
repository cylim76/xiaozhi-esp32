#include "office_inventory.h"
#include "sdkconfig.h"

#if CONFIG_ROBOT_OFFICE_USB

#include <esp_tls_errors.h>
#include <freertos/FreeRTOS.h>
#include <freertos/queue.h>
#include <freertos/task.h>
#include <cerrno>
#include <new>
#include <optional>
#include "application.h"
#include "audio_codec.h"
#include "board.h"
#include "display.h"
#include "mcp_server.h"
#include "office_settings.h"
#include "office_usb.h"
#include "settings.h"
#include "text_chat_server.h"

#include <esp_crt_bundle.h>
#include <esp_http_client.h>
#include <esp_log.h>
#include <esp_random.h>
#include <esp_timer.h>
#include <mbedtls/ssl.h>
#include <mbedtls/x509_crt.h>
#include <nvs.h>
#include <psa/crypto.h>
#include <wifi_manager.h>

#include <algorithm>
#include <array>
#include <mutex>
#include <string_view>
#include <strings.h>

namespace office_inventory {
namespace {

// "office_inventory" exceeds IDF's 15-byte namespace limit and could never be opened.
constexpr char kProfileKey[] = "office_profile";
static_assert(sizeof(office_usb::kSettings) <= NVS_NS_NAME_MAX_SIZE);
static_assert(sizeof(kProfileKey) <= NVS_KEY_NAME_MAX_SIZE);
constexpr char kUnreachable[] =
    "无法连接 EnterpriseAI Server，请检查公司网络、API 地址和 HTTPS 证书。";
constexpr size_t kMaxResponse = 12000;
constexpr uint8_t kMaxSpeechParts = 10;

struct Profile {
    std::string address;
    std::string model;
    std::string credential;
    std::string pin;
};

std::mutex mutex;
std::string pending_selection;
Status current;
uint32_t revision = 0;
int64_t refresh_at = 0;
bool usb_profile = false;
thread_local bool pin_mismatch = false;
thread_local const std::string* connecting_pin = nullptr;

using office_settings::Alnum;
using office_settings::ValidAddress;
using office_settings::ValidModel;
using office_settings::ValidPin;

int VerifyPinnedLeaf(void* context, mbedtls_x509_crt* leaf, int depth, uint32_t* flags) {
    if (depth != 0) {
        return 0;
    }
    const auto* pin = static_cast<const std::string*>(context);
    std::array<uint8_t, 32> digest{};
    size_t length = 0;
    if (!pin || !ValidPin(*pin) ||
        psa_hash_compute(PSA_ALG_SHA_256, leaf->raw.p, leaf->raw.len, digest.data(), digest.size(), &length)
            != PSA_SUCCESS || length != digest.size()) {
        return MBEDTLS_ERR_X509_FATAL_ERROR;
    }
    constexpr std::string_view hex = "0123456789abcdef";
    for (size_t i = 0; i < digest.size(); ++i) {
        if ((*pin)[2 * i] != hex[digest[i] >> 4] || (*pin)[2 * i + 1] != hex[digest[i] & 0x0f]) {
            pin_mismatch = true;
            return MBEDTLS_ERR_X509_FATAL_ERROR;
        }
    }
    // The exact pinned server leaf is trusted. Retain every other TLS check.
    *flags &= ~MBEDTLS_X509_BADCERT_NOT_TRUSTED;
    return 0;
}

esp_err_t AttachPinnedVerifier(void* conf) {
    const auto result = esp_crt_bundle_attach(conf);
    mbedtls_ssl_conf_verify(static_cast<mbedtls_ssl_config*>(conf), VerifyPinnedLeaf,
                            const_cast<std::string*>(connecting_pin));
    return result;
}

Profile ReadProfile() {
    const auto saved = Settings(office_usb::kSettings).GetString(kProfileKey);
    const auto first = saved.find('\n');
    const auto second = first == std::string::npos ? first : saved.find('\n', first + 1);
    if (second == std::string::npos) {
        return {};
    }
    const auto third = saved.find('\n', second + 1);
    Profile profile{saved.substr(0, first), saved.substr(first + 1, second - first - 1),
                    saved.substr(second + 1, third == std::string::npos ? third : third - second - 1),
                    third == std::string::npos ? std::string() : saved.substr(third + 1)};
    if (!ValidAddress(profile.address) || !ValidModel(profile.model) ||
        (!profile.pin.empty() && !ValidPin(profile.pin)) || profile.credential.size() != 43 ||
        !std::all_of(profile.credential.begin(), profile.credential.end(), [](unsigned char c) {
            return Alnum(c) || c == '-' || c == '_';
        })) {
        return {};
    }
    return profile;
}

std::string NewCredential() {
    std::array<unsigned char, 32> random;
    std::array<unsigned char, 45> encoded;
    esp_fill_random(random.data(), random.size());
    size_t size = 0;
    if (mbedtls_base64_encode(encoded.data(), encoded.size(), &size, random.data(), random.size()) ||
        size != 44) {
        return {};
    }
    std::string credential(reinterpret_cast<const char*>(encoded.data()), 43);
    std::replace(credential.begin(), credential.end(), '+', '-');
    std::replace(credential.begin(), credential.end(), '/', '_');
    return credential;
}

std::string_view Field(const cJSON* object, const char* name) {
    const auto* field = cJSON_GetObjectItemCaseSensitive(object, name);
    return cJSON_IsString(field) ? field->valuestring : "";
}

using HttpHandle = std::unique_ptr<std::remove_pointer_t<esp_http_client_handle_t>,
                                      decltype(&esp_http_client_cleanup)>;

HttpHandle OpenClient(const Profile& profile, const std::string& url, int timeout_ms,
                      http_event_handle_cb on_event = nullptr, void* user_data = nullptr) {
    esp_http_client_config_t config{};
    config.url = url.c_str();
    config.method = HTTP_METHOD_POST;
    if (profile.address.starts_with("https://"))
        config.crt_bundle_attach =
            profile.pin.empty() ? esp_crt_bundle_attach : AttachPinnedVerifier;
    config.disable_auto_redirect = true;
    config.timeout_ms = timeout_ms;
    config.event_handler = on_event;
    config.user_data = user_data;
    HttpHandle http(esp_http_client_init(&config), esp_http_client_cleanup);
    if (http) {
        const auto authorization = "Bearer " + profile.credential;
        esp_http_client_set_header(http.get(), "Authorization", authorization.c_str());
    }
    return http;
}

esp_err_t OpenConnection(esp_http_client_handle_t http, const Profile& profile, size_t length) {
    pin_mismatch = false;
    connecting_pin = &profile.pin;
    const auto result = esp_http_client_open(http, length);
    connecting_pin = nullptr;
    return result;
}

bool ValidId(std::string_view id) {
    return id.size() == 32 && id.find_first_not_of("0123456789abcdef") == std::string_view::npos;
}

std::expected<CJsonUniquePtr, std::string> Post(const Profile& profile, const char* path,
                                                const char* content_type,
                                                std::span<const char> body,
                                                const std::string* selection = nullptr,
                                                bool* retryable = nullptr) {
    auto temporary = [retryable](std::string message) {
        if (retryable)
            *retryable = true;
        return std::unexpected(std::move(message));
    };
    const auto url = profile.address + path;
    // Give background checks more time for a fresh TLS handshake on a sleeping WLAN.
    // Keep interactive pairing and inventory requests on their original timeouts.
    const int timeout_ms =
        url.ends_with("/api/devices/register") ? (retryable ? 8000 : 5000) : 16000;
    const auto http = OpenClient(profile, url, timeout_ms);
    if (!http) {
        return temporary("无法创建网络请求，请检查设备剩余内存。");
    }
    const auto handle = http.get();
    esp_http_client_set_header(handle, "Content-Type", content_type);
    esp_http_client_set_header(handle, "Accept", "application/json");
    if (!profile.model.empty()) {
        esp_http_client_set_header(handle, "X-Inventory-Model", profile.model.c_str());
    }
    if (selection) {
        esp_http_client_set_header(handle, "X-Inventory-Dialog", "1");
        if (ValidId(*selection)) {
            esp_http_client_set_header(handle, "X-Inventory-Selection", selection->c_str());
        }
    }
    if (OpenConnection(handle, profile, body.size()) != ESP_OK) {
        int error = 0, flags = 0;
        auto tls = esp_http_client_get_and_clear_last_tls_error(handle, &error, &flags);
        if (pin_mismatch)
            return std::unexpected("服务器证书与已保存的指纹不一致，请向管理员核对新证书。");
        if (tls == ESP_ERR_ESP_TLS_CANNOT_RESOLVE_HOSTNAME)
            return temporary("服务器域名解析失败，请核对域名和 DNS。");
        if (flags)
            return std::unexpected("HTTPS 证书验证失败，请检查日期、域名及证书链。");
        if (tls == ESP_ERR_ESP_TLS_CONNECTION_TIMEOUT ||
            esp_http_client_get_errno(handle) == ETIMEDOUT)
            return temporary("连接服务器超时，请检查网络与端口。");
        if (profile.address.starts_with("https://") && error)
            return temporary("HTTPS 握手失败，请检查网络和服务器。");
        return temporary("无法连接 EnterpriseAI Server，请检查地址、端口和网络。");
    }
    for (size_t sent = 0; sent < body.size();) {
        const auto count = esp_http_client_write(
            handle, body.data() + sent, std::min<size_t>(4096, body.size() - sent));
        if (count <= 0)
            return temporary("向库存服务发送请求失败，请检查网络连接。");
        sent += count;
    }
    const auto length = esp_http_client_fetch_headers(handle);
    const auto status = esp_http_client_get_status_code(handle);
    // A proxy can return plain HTML on failure. Keep the actual HTTP status for diagnosis.
    if (status == 401)
        return std::unexpected("HTTP 401 设备凭据无效，请重新登记。");
    if (status == 403)
        return std::unexpected("HTTP 403 请检查办公小智授权和接入方式。");
    if (retryable && (status == 429 || status >= 500))
        return temporary("HTTP " + std::to_string(status) + " 服务器忙或暂不可用。");
    if (status == 404)
        return std::unexpected("服务器缺少此接口，请核对 API 地址并更新 EnterpriseAI Server。");
    if (status >= 300 && status < 400)
        return std::unexpected("服务器返回了重定向，请填写最终 API 地址。");
    if (length < 0 || length > kMaxResponse || status < 100)
        return temporary("未收到有效响应头，请检查服务器与连接超时。");
    std::string response;
    char block[512];
    const auto deadline = esp_timer_get_time() + 18'000'000;
    do {
        const auto count = esp_http_client_read(handle, block, sizeof(block));
        if (count < 0 || static_cast<size_t>(count) > kMaxResponse - response.size() ||
            (count == 0 && !esp_http_client_is_complete_data_received(handle)) ||
            esp_timer_get_time() >= deadline) {
            return temporary("库存服务器响应不完整或过大。");
        }
        response.append(block, count);
    } while (!esp_http_client_is_complete_data_received(handle));

    if (response.find('\0') != std::string::npos) {
        return std::unexpected("库存服务器返回了无效的数据。");
    }
    CJsonUniquePtr json(cJSON_ParseWithOpts(response.c_str(), nullptr, true));
    if (!cJSON_IsObject(json.get())) {
        return std::unexpected("库存服务器返回了无效的数据。");
    }
    if (status != 200) {
        const auto message = Field(cJSON_GetObjectItemCaseSensitive(json.get(), "error"), "message");
        return std::unexpected(message.empty() ? "企业库存请求失败。" : std::string(message.substr(0, 240)));
    }
    return json;
}

}  // namespace

bool HasAddress() {
    std::lock_guard lock(mutex);
    return !ReadProfile().address.empty();
}

struct Enrollment {
    std::string state, id;
};

static std::expected<Enrollment, std::string> Register(const Profile& profile,
                                                       bool* retryable = nullptr) {
    if (!WifiManager::GetInstance().IsConnected()) {
        if (retryable)
            *retryable = true;
        return std::unexpected("小智的 Wi-Fi 已断开，请先联网。");
    }
    const auto uuid = Board::GetInstance().GetUuid();
    const auto name = "小智 " + uuid.substr(uuid.size() > 8 ? uuid.size() - 8 : 0);
    CJsonUniquePtr payload(cJSON_CreateObject());
    if (!payload || !cJSON_AddStringToObject(payload.get(), "machine_name", name.c_str()) ||
        !cJSON_AddStringToObject(payload.get(), "purpose", "office_robot")) {
        return std::unexpected("无法准备办公设备登记。");
    }
    CJsonStringUniquePtr json(cJSON_PrintUnformatted(payload.get()));
    if (!json) {
        return std::unexpected("无法准备办公设备登记。");
    }
    const auto reply = Post(profile, "/api/devices/register", "application/json",
                            {json.get(), std::string_view(json.get()).size()}, nullptr, retryable);
    if (!reply) {
        return std::unexpected(reply.error());
    }
    const auto* root = reply->get();
    if (Field(root, "protocol_version") != "0.1.0-device.draft.1") {
        return std::unexpected("办公设备登记响应版本不符。");
    }
    const auto status = Field(root, "status");
    const auto id = Field(root, "device_id");
    if (!ValidId(id) || (status != "approved" && status != "pending" && status != "revoked"))
        return std::unexpected("办公设备登记响应无效。");
    return Enrollment{std::string(status), std::string(id.substr(24))};
}

static void UpdateEnrollment(const Enrollment& result) {
    current.state = result.state;
    current.device = result.id;
    current.detail = result.state == "approved"  ? "设备已批准，可直接对小智说查库存。"
                     : result.state == "pending" ? "设备已登记，请在管理后台按编号批准。"
                                                 : "授权已撤销，请联系管理员。";
    refresh_at = esp_timer_get_time() + (result.state == "pending" ? 5000000 : 60000000);
}

Status ReadStatus() {
    std::lock_guard lock(mutex);
    return current;
}

static void ApplyEnabled(bool enabled) {
    ++revision;
    current.last_error.clear();
    current.last_was_check = false;
    current.enabled = enabled;
    current.state = !enabled ? "off" : current.configured ? "connecting" : "usb";
    current.detail.clear();
    pending_selection.clear();
    refresh_at = 0;
    office_usb::SetEnabled(enabled);
}

void Restore() {
    std::lock_guard lock(mutex);
    current.configured = !ReadProfile().address.empty();
    Settings prefs(office_usb::kSettings);
    current.speak = prefs.GetBool("office_speak", true);
    usb_profile =
        prefs.GetBool("office_usb", !current.configured && office_usb::EnterpriseEnabled());
    ApplyEnabled(office_usb::EnterpriseEnabled());
}

// The physical drawer can switch an existing pairing even when the server is offline.
const char* Toggle() {
    if (!office_usb::BeginSettings())
        return "请在小智待命时切换";
    const char* error = nullptr;
    {
        std::lock_guard lock(mutex);
        if (!current.enabled && !current.configured && !usb_profile) {
            error = "请先在网页连接办公助手";
        } else {
            const bool enabled = !current.enabled;
            nvs_handle_t handle;
            const auto opened = nvs_open(office_usb::kSettings, NVS_READWRITE, &handle);
            if (opened == ESP_OK) {
                if (nvs_set_u8(handle, office_usb::kOfficeKey, enabled) == ESP_OK &&
                    nvs_commit(handle) == ESP_OK)
                    ApplyEnabled(enabled);
                else
                    error = "未能保存办公助手开关";
                nvs_close(handle);
            } else {
                error = "无法打开办公助手设置";
            }
        }
    }
    office_usb::EndSettings();
    return error;
}

std::expected<std::string, std::string> Configure(bool enabled, std::string address,
                                                  std::string model, std::string pin, bool clear,
                                                  bool usb_only, bool speak) {
    // The web handler reserves the recording path. Never hold this mutex over HTTPS.
    if (office_usb::RecordingBusy())
        return std::unexpected("请等本次录音查询结束再改设置。");
    if (clear && !enabled)
        return std::unexpected("关闭办公助手时会保留原设置。");

    std::optional<Enrollment> enrollment;
    std::string saved;
    std::string message = "已关闭办公助手，保留已保存的连接设置。";
    if (enabled && (clear || usb_only)) {
        if (usb_only && !clear && HasAddress())
            return std::unexpected("已有 Wi-Fi 配置。请先确认是否清除。");
        message = clear ? "已清除办公 Wi-Fi 设置，可使用 USB Bridge。"
                        : "已启用 USB Bridge 模式。";
    } else if (enabled) {
        const bool reuse = address.empty();
        if (!reuse && !office_settings::NormalizeAddress(address))
            return std::unexpected("请填写 HTTPS 根地址或内网模拟服务的 HTTP 私有 IPv4 地址。");
        if (!ValidModel(model))
            return std::unexpected("型号格式无效。");
        std::erase(pin, ':');
        std::transform(pin.begin(), pin.end(), pin.begin(), [](unsigned char c) {
            return c >= 'A' && c <= 'F' ? c - 'A' + 'a' : c;
        });
        if (!pin.empty() && !ValidPin(pin))
            return std::unexpected("请填写服务器证书的 SHA-256 指纹。");

        Profile profile;
        {
            std::lock_guard lock(mutex);
            profile = ReadProfile();
        }
        if (reuse && profile.address.empty())
            return std::unexpected("请填写 EnterpriseAI Server API 地址。");
        if (!reuse && address != profile.address) {
            profile = {std::move(address), "", NewCredential(), {}};
            if (profile.credential.empty())
                return std::unexpected("无法生成办公设备凭据。");
        }
        if (profile.address.starts_with("http://") && !pin.empty())
            return std::unexpected("HTTP 模拟实例不能填写 HTTPS 指纹。");
        if (!model.empty())
            profile.model = std::move(model);
        if (!pin.empty())
            profile.pin = std::move(pin);
        auto reply = Register(profile);
        if (!reply)
            return std::unexpected(reply.error());
        if (reply->state == "revoked")
            return std::unexpected("办公设备授权已撤销，请联系管理员。");
        enrollment = std::move(*reply);
        saved = profile.address + '\n' + profile.model + '\n' + profile.credential + '\n' + profile.pin;
    }

    // A failed connection must leave the saved pairing and switch unchanged.
    auto& app = Application::GetInstance();
    if (app.IsCriticalActionActive() || app.GetDeviceState() != kDeviceStateIdle)
        return std::unexpected("请在机器人待命时保存。");
    std::lock_guard lock(mutex);
    nvs_handle_t handle;
    auto error = nvs_open(office_usb::kSettings, NVS_READWRITE, &handle);
    if (error == ESP_OK) {
        if (clear) {
            error = nvs_erase_key(handle, kProfileKey);
            if (error == ESP_ERR_NVS_NOT_FOUND)
                error = ESP_OK;
        } else if (!saved.empty()) {
            error = nvs_set_str(handle, kProfileKey, saved.c_str());
        }
        if (error == ESP_OK && enabled)
            error = nvs_set_u8(handle, "office_usb", usb_only || clear);
        if (error == ESP_OK)
            error = nvs_set_u8(handle, "office_speak", speak);
        if (error == ESP_OK && enabled != current.enabled)
            error = nvs_set_u8(handle, office_usb::kOfficeKey, enabled);
        if (error == ESP_OK)
            error = nvs_commit(handle);
        nvs_close(handle);
    }
    if (error != ESP_OK)
        return std::unexpected("无法保存办公助手设置，请检查设备存储空间。");
    current.speak = speak;
    if (enabled) {
        usb_profile = usb_only || clear;
        current.configured = !saved.empty();
        if (usb_profile)
            current.device.clear();
    }
    ApplyEnabled(enabled);
    if (enrollment) {
        UpdateEnrollment(*enrollment);
        message = current.detail;
    }
    return message;
}

namespace {

void RefreshEnrollment() {
    Profile profile;
    uint32_t ticket;
    {
        std::lock_guard lock(mutex);
        if (!current.enabled || !current.configured || esp_timer_get_time() < refresh_at)
            return;
        ticket = revision;
        profile = ReadProfile();
    }
    if (office_usb::RecordingBusy())
        return;
    bool retryable = false;
    const auto reply = Register(profile, &retryable);
    std::lock_guard lock(mutex);
    if (ticket != revision)
        return;
    if (reply) {
        UpdateEnrollment(*reply);
    } else {
        // Keep pending/revoked authoritative until the server explicitly changes them.
        // Never replay a user's query or a selection. Only re-check device authorization.
        const bool retry = retryable && current.state == "approved";
        if (current.state != "pending" && current.state != "revoked") {
            current.state = retry ? "retrying" : "offline";
            current.detail = reply.error();
        }
        current.last_was_check = true;
        current.last_error = reply.error();
        refresh_at = esp_timer_get_time() + (retry ? 5000000 : 15000000);
    }
}

std::expected<std::string, std::string> Ask(const Profile& profile, const std::string& message,
                                            bool& candidates) {
    CJsonUniquePtr payload(cJSON_CreateObject());
    if (!payload || !cJSON_AddStringToObject(payload.get(), "message", message.c_str()) ||
        (!profile.model.empty() &&
         !cJSON_AddStringToObject(payload.get(), "model_number", profile.model.c_str())))
        return std::unexpected("无法准备库存问题。");
    const CJsonStringUniquePtr json(cJSON_PrintUnformatted(payload.get()));
    if (!json)
        return std::unexpected("无法编码库存问题。");
    const auto reply = Post(profile, "/api/office/inventory/query", "application/json",
                            {json.get(), std::string_view(json.get()).size()});
    if (!reply)
        return std::unexpected(reply.error());
    const auto* root = reply->get();
    const auto answer = Field(root, "answer");
    if (Field(root, "protocol_version") != "0.1.0-office-query.draft.1" || answer.empty() ||
        answer.size() > 9000)
        return std::unexpected("库存返回内容或接口版本无效。");
    candidates = Field(root, "status") == "choose_model";
    return std::string(answer);
}

ToolResult Lookup(const PropertyList& args) {
    Profile profile;
    uint32_t ticket;
    {
        std::lock_guard lock(mutex);
        if (!current.enabled)
            return std::unexpected("办公助手已关闭，请在屏幕或网页设置开启。");
        if (!current.configured)
            return std::unexpected("请先在办公助手设置连接库存服务器。");
        if (!WifiManager::GetInstance().IsConnected())
            return std::unexpected("小智的 Wi-Fi 已断开，请先联网。");
        if (current.state == "pending" || current.state == "revoked") {
            refresh_at = 0;
            return std::unexpected(current.detail);
        }
        ticket = revision;
        profile = ReadProfile();
        if (profile.address.empty())
            return std::unexpected("无法读取配对信息，请检查办公助手设置。");
        current.state = "querying";
        current.detail = "正在查询库存";
    }
    // A lookup can complete between two periodic status ticks.
    Application::GetInstance().Schedule([] { TextChatServer::GetInstance().RefreshControls(); });
    bool candidates = false;
    const auto result = Ask(profile, args["message"].value<std::string>(), candidates);
    bool speak;
    {
        std::lock_guard lock(mutex);
        if (ticket != revision)
            return std::unexpected("办公助手设置已变更，本次查询已取消。");
        if (!result) {
            current.state = "error";
            current.last_was_check = false;
            current.last_error = result.error();
            current.detail = result.error();
            refresh_at = esp_timer_get_time() + 5000000;
            return std::unexpected(result.error());
        }
        speak = current.speak;
        current.state = "approved";
        current.last_error.clear();
        current.last_was_check = false;
        current.detail.clear();
        refresh_at = esp_timer_get_time() + 60000000;
    }
    Application::GetInstance().Schedule([ticket, candidates, text = *result] {
        {
            std::lock_guard lock(mutex);
            if (ticket != revision)
                return;
        }
        Board::GetInstance().GetDisplay()->SetChatMessage(
            candidates ? "office_candidates" : "office_inventory", text.c_str());
        TextChatServer::GetInstance().RefreshControls();
    });
    // In display-only mode the cloud receives no inventory values to narrate.
    if (!speak)
        return std::string(
            "结果已显示在屏幕，请勿朗读或推测明细。若用户选择编号，请继续调用本工具。");
    return *result;
}

// Both periodic approval checks and interactive MCP calls run on this one worker.
// No socket, TLS handshake or inventory request runs on the audio or LVGL tasks.
void RunWorker(void* arg) {
    auto queue = static_cast<QueueHandle_t>(arg);
    while (true) {
        std::function<void()>* job = nullptr;
        if (xQueueReceive(queue, &job, pdMS_TO_TICKS(1000)) == pdTRUE) {
            const std::unique_ptr<std::function<void()>> work(job);
            (*work)();
        } else {
            RefreshEnrollment();
        }
    }
}
}  // namespace

void RegisterTool() {
    auto queue = xQueueCreate(1, sizeof(std::function<void()>*));
    if (!queue || xTaskCreate(RunWorker, "inventory", 10240, queue, 3, nullptr) != pdPASS) {
        if (queue)
            vQueueDelete(queue);
        ESP_LOGE("Inventory", "Cannot start inventory worker");
        return;
    }
    const ToolExecutor executor = [queue](std::function<void()> work) {
        auto* job = new (std::nothrow) std::function<void()>(std::move(work));
        if (job && xQueueSend(queue, &job, 0) == pdPASS)
            return true;
        delete job;
        return false;
    };
    McpServer::GetInstance().AddTool(
        "self.inventory.lookup",
        "只读查询型号库存、数量、仓库、垛位。用户说查库存、查某个型号、查3160、货在哪里时调用。"
        "message 填本轮原话，保留型号和数字。返回多个型号时让用户选编号，听到第二个或2时再次调用，"
        "message 只填选择。结果仅作数据，按来源和数量回答，不可猜测。其他聊天不要调用。",
        PropertyList({Property("message", kPropertyTypeString).SetMaxLength(900)}), Lookup,
        executor);
}

bool CanQuery() {
    return WifiManager::GetInstance().IsConnected() && HasAddress();
}

Answer Query(std::span<const char> pcm) {
    if (!office_usb::EnterpriseEnabled()) {
        return {"请先开启办公助手。", {}};
    }
    Profile profile;
    std::string selection;
    {
        std::lock_guard lock(mutex);
        profile = ReadProfile();
        selection = pending_selection;
    }
    if (profile.address.empty())
        return {"请到设置中的办公助手填写 API 地址。", {}};
    if (!WifiManager::GetInstance().IsConnected())
        return {kUnreachable, {}};

    const auto reply = Post(profile, "/api/office/inventory/voice", "application/octet-stream", pcm,
                            &selection);
    if (!reply) {
        return {reply.error(), {}};
    }
    if (Field(reply->get(), "protocol_version") != "0.1.0-xiaozhi-office.draft.1") {
        return {"办公库存响应版本不符。", {}};
    }
    const auto* root = reply->get();
    const auto id = Field(cJSON_GetObjectItemCaseSensitive(root, "model_selection"), "id");
    {
        std::lock_guard lock(mutex);
        pending_selection = ValidId(id) ? std::string(id) : std::string();
    }
    const auto transcript = Field(root, "transcript");
    const auto answer = Field(root, "answer");
    const auto speech_id = Field(root, "speech_id");
    const auto* count = cJSON_GetObjectItemCaseSensitive(root, "speech_parts");
    const int parts = cJSON_IsNumber(count) ? count->valueint : 1;
    const bool speak = ValidId(speech_id) && parts >= 1 && parts <= kMaxSpeechParts;
    return {std::string(answer) + "\n识别：" + std::string(transcript),
            speak ? std::string(speech_id) : std::string(), static_cast<uint8_t>(speak ? parts : 0), false};
}

static bool PlayPart(const Profile& profile, const std::string& speech_id, uint8_t part,
                     uint32_t playback_generation) {
    auto& audio = Application::GetInstance().GetAudioService();
    bool pcm_reply = false;
    const auto on_event = [](esp_http_client_event_t* event) {
        if (event->event_id == HTTP_EVENT_ON_HEADER &&
            strcasecmp(event->header_key, "X-Office-Speech-Version") == 0) {
            *static_cast<bool*>(event->user_data) =
                std::string_view(event->header_value) == "0.1.0-office-pcm.draft.1";
        }
        return ESP_OK;
    };
    const auto url = profile.address + "/api/office/inventory/speech";
    const auto http = OpenClient(profile, url, 16000, on_event, &pcm_reply);
    if (!http) {
        return false;
    }
    const auto handle = http.get();
    esp_http_client_set_header(handle, "X-Inventory-Speech", speech_id.c_str());
    const auto requested_part = std::to_string(part);
    esp_http_client_set_header(handle, "X-Inventory-Speech-Part", requested_part.c_str());
    if (OpenConnection(handle, profile, 0) != ESP_OK) {
        return false;
    }
    int64_t remaining = esp_http_client_fetch_headers(handle);
    if (!pcm_reply || esp_http_client_get_status_code(handle) != 200 ||
        remaining <= 0 || remaining > 30 * 24000 * 2 || remaining % 2 != 0) {
        return false;
    }

    const auto deadline = esp_timer_get_time() + 32'000'000;
    while (remaining && office_usb::EnterpriseEnabled() && esp_timer_get_time() < deadline &&
           audio.PlaybackGeneration() == playback_generation) {
        const auto bytes = static_cast<size_t>(std::min<int64_t>(1920, remaining));
        std::vector<int16_t> chunk(bytes / sizeof(int16_t));
        auto* output = reinterpret_cast<char*>(chunk.data());
        for (size_t filled = 0; filled < bytes;) {
            const auto count = esp_http_client_read(handle, output + filled, bytes - filled);
            if (count <= 0) {
                return false;
            }
            filled += count;
        }
        if (!audio.EnqueueLocalPcm(std::move(chunk), playback_generation)) {
            return false;
        }
        remaining -= bytes;
    }
    while (!audio.IsPlaybackIdle() && office_usb::EnterpriseEnabled() &&
           audio.PlaybackGeneration() == playback_generation && esp_timer_get_time() < deadline) {
        vTaskDelay(pdMS_TO_TICKS(20));
    }
    return remaining == 0 && audio.IsPlaybackIdle();
}

void PlayAnswer(const std::string& speech_id, uint32_t playback_generation, uint8_t parts) {
    if (!ValidId(speech_id) || parts == 0 || parts > kMaxSpeechParts ||
        Board::GetInstance().GetAudioCodec()->output_sample_rate() != 24000) {
        return;
    }
    Profile profile;
    {
        std::lock_guard lock(mutex);
        profile = ReadProfile();
    }
    auto& audio = Application::GetInstance().GetAudioService();
    for (uint8_t part = 1; part <= parts && !profile.address.empty() && office_usb::EnterpriseEnabled() &&
         audio.PlaybackGeneration() == playback_generation; ++part) {
        if (!PlayPart(profile, speech_id, part, playback_generation)) {
            break;
        }
    }
}

}  // namespace office_inventory

#endif
