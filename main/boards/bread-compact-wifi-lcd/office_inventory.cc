#include "office_inventory.h"
#include "sdkconfig.h"

#if CONFIG_ROBOT_OFFICE_USB

#include "application.h"
#include "audio_codec.h"
#include "board.h"
#include "mcp_server.h"
#include "office_usb.h"
#include "office_settings.h"
#include "settings.h"

#include <esp_crt_bundle.h>
#include <esp_http_client.h>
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

HttpHandle OpenClient(const Profile& profile, const std::string& url,
                      http_event_handle_cb on_event = nullptr, void* user_data = nullptr) {
    esp_http_client_config_t config{};
    config.url = url.c_str();
    config.method = HTTP_METHOD_POST;
    config.crt_bundle_attach = profile.pin.empty() ? esp_crt_bundle_attach : AttachPinnedVerifier;
    config.disable_auto_redirect = true;
    config.timeout_ms = url.ends_with("/api/devices/register") ? 5000 : 16000;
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
    connecting_pin = &profile.pin;
    const auto result = esp_http_client_open(http, length);
    connecting_pin = nullptr;
    return result;
}

bool ValidId(std::string_view id) {
    return id.size() == 32 && id.find_first_not_of("0123456789abcdef") == std::string_view::npos;
}

std::expected<CJsonUniquePtr, std::string> Post(const Profile& profile, const char* path,
                                              const char* content_type, std::span<const char> body,
                                              const std::string* selection = nullptr) {
    const auto url = profile.address + path;
    const auto http = OpenClient(profile, url);
    if (!http) {
        return std::unexpected(kUnreachable);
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
        return std::unexpected(kUnreachable);
    }
    for (size_t sent = 0; sent < body.size();) {
        const auto count = esp_http_client_write(
            handle, body.data() + sent, std::min<size_t>(4096, body.size() - sent));
        if (count <= 0) {
            return std::unexpected(kUnreachable);
        }
        sent += count;
    }
    const auto length = esp_http_client_fetch_headers(handle);
    const auto status = esp_http_client_get_status_code(handle);
    if (length < 0 || length > kMaxResponse || status < 100) {
        return std::unexpected(kUnreachable);
    }
    std::string response;
    char block[512];
    const auto deadline = esp_timer_get_time() + 18'000'000;
    do {
        const auto count = esp_http_client_read(handle, block, sizeof(block));
        if (count < 0 || static_cast<size_t>(count) > kMaxResponse - response.size() ||
            (count == 0 && !esp_http_client_is_complete_data_received(handle)) ||
            esp_timer_get_time() >= deadline) {
            return std::unexpected("库存服务器响应不完整或过大。");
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
        if (status == 403 && message.empty()) {
            return std::unexpected("请核对企业 HTTPS 与办公小智授权。");
        }
        if (status == 404) {
            return std::unexpected("Server 尚无办公 Wi-Fi 语音接口。");
        }
        return std::unexpected(message.empty() ? "企业库存请求失败。" : std::string(message.substr(0, 240)));
    }
    return json;
}

}  // namespace

bool HasAddress() {
    std::lock_guard lock(mutex);
    return !ReadProfile().address.empty();
}

static std::expected<std::string, std::string> Register(const Profile& profile) {
    if (!WifiManager::GetInstance().IsConnected())
        return std::unexpected(kUnreachable);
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
                            {json.get(), std::string_view(json.get()).size()});
    if (!reply) {
        return std::unexpected(reply.error());
    }
    const auto* root = reply->get();
    if (Field(root, "protocol_version") != "0.1.0-device.draft.1") {
        return std::unexpected("办公设备登记响应版本不符。");
    }
    const auto status = Field(root, "status");
    if (status == "approved") {
        return "已连接 EnterpriseAI Server，设备已获批准。短按 BOOT 可查询库存。";
    }
    if (status == "revoked") {
        return std::unexpected("办公设备已被撤销，请联系管理员。");
    }
    const auto id = Field(root, "device_id");
    if (status == "pending" && id.size() == 32) {
        return "设备已登记，请批准编号后八位 " + std::string(id.substr(24)) + " 的办公小智。";
    }
    return std::unexpected("办公设备登记响应无效。");
}

std::expected<std::string, std::string> Configure(bool enabled, std::string address,
                                                  std::string model, std::string pin, bool clear,
                                                  bool usb_only) {
    // The web handler reserves the recording path. Never hold this mutex over HTTPS.
    if (office_usb::RecordingBusy())
        return std::unexpected("请等本次录音查询结束再改设置。");
    if (clear && !enabled)
        return std::unexpected("关闭办公助手时会保留原设置。");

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
            return std::unexpected("请填写 EnterpriseAI Server 的 HTTPS 根地址或 /api 地址。");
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
        if (!model.empty())
            profile.model = std::move(model);
        if (!pin.empty())
            profile.pin = std::move(pin);
        auto reply = Register(profile);
        if (!reply)
            return std::unexpected(reply.error());
        message = std::move(*reply);
        saved = profile.address + '\n' + profile.model + '\n' + profile.credential + '\n' + profile.pin;
    }

    // A failed connection must leave both the current profile and mode alone.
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
        if (error == ESP_OK && enabled != office_usb::IsOfficeMode())
            error = nvs_set_u8(handle, office_usb::kOfficeKey, enabled);
        if (error == ESP_OK)
            error = nvs_commit(handle);
        nvs_close(handle);
    }
    if (error != ESP_OK)
        return std::unexpected("无法保存办公助手设置，请检查设备存储空间。");
    pending_selection.clear();
    return message;
}

bool CanQuery() {
    return WifiManager::GetInstance().IsConnected() && HasAddress();
}

Answer Query(std::span<const char> pcm) {
    if (!office_usb::EnterpriseEnabled()) {
        return {"家庭模式已关闭企业库存。", {}};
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
    const auto http = OpenClient(profile, url, on_event, &pcm_reply);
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
