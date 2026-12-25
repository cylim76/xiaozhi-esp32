#include "office_inventory.h"
#include "sdkconfig.h"

#if CONFIG_ROBOT_OFFICE_USB

#include "application.h"
#include "audio_codec.h"
#include "board.h"
#include "mcp_server.h"
#include "office_usb.h"
#include "settings.h"

#include <esp_crt_bundle.h>
#include <esp_http_client.h>
#include <esp_random.h>
#include <esp_timer.h>
#include <wifi_manager.h>

#include <algorithm>
#include <array>
#include <charconv>
#include <mutex>
#include <string_view>
#include <strings.h>

namespace office_inventory {
namespace {

constexpr char kNamespace[] = "office_inventory";
constexpr size_t kMaxResponse = 12000;

struct Profile {
    std::string address;
    std::string model;
    std::string credential;
};

std::mutex mutex;
std::string pending_selection;

bool Alnum(unsigned char c) {
    return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
}

bool ValidAddress(std::string_view address) {
    if (!address.starts_with("https://") || address.size() <= 8 || address.size() > 160) {
        return false;
    }
    address.remove_prefix(8);
    const auto colon = address.find(':');
    const auto host = address.substr(0, colon);
    if (host.empty() || !Alnum(host.front()) || !Alnum(host.back()) ||
        !std::all_of(host.begin(), host.end(), [](unsigned char c) {
            return Alnum(c) || c == '.' || c == '-';
        })) {
        return false;
    }
    if (colon == std::string_view::npos) {
        return true;
    }
    const auto port = address.substr(colon + 1);
    unsigned value = 0;
    const auto [end, error] = std::from_chars(port.data(), port.data() + port.size(), value);
    return error == std::errc{} && end == port.data() + port.size() && value > 0 && value <= 65535;
}

bool ValidModel(std::string_view model) {
    return model.empty() || (model.size() <= 64 && Alnum(model.front()) && Alnum(model.back()) &&
        std::all_of(model.begin(), model.end(), [](unsigned char c) {
            return Alnum(c) || c == '.' || c == '_' || c == '/' || c == '-';
        }));
}

Profile ReadProfile() {
    const auto saved = Settings(kNamespace).GetString("profile");
    const auto first = saved.find('\n');
    const auto second = first == std::string::npos ? first : saved.find('\n', first + 1);
    if (second == std::string::npos) {
        return {};
    }
    Profile profile{saved.substr(0, first), saved.substr(first + 1, second - first - 1),
                    saved.substr(second + 1)};
    if (!ValidAddress(profile.address) || !ValidModel(profile.model) ||
        profile.credential.size() != 43 ||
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
    config.crt_bundle_attach = esp_crt_bundle_attach;
    config.disable_auto_redirect = true;
    config.timeout_ms = 16000;
    config.event_handler = on_event;
    config.user_data = user_data;
    HttpHandle http(esp_http_client_init(&config), esp_http_client_cleanup);
    if (http) {
        const auto authorization = "Bearer " + profile.credential;
        esp_http_client_set_header(http.get(), "Authorization", authorization.c_str());
    }
    return http;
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
        return std::unexpected("无法启动企业 HTTPS 连接。");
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
    if (esp_http_client_open(handle, body.size()) != ESP_OK) {
        return std::unexpected("企业 HTTPS 连接失败，请核对 Wi-Fi、证书和地址。");
    }
    for (size_t sent = 0; sent < body.size();) {
        const auto count = esp_http_client_write(
            handle, body.data() + sent, std::min<size_t>(4096, body.size() - sent));
        if (count <= 0) {
            return std::unexpected("上传录音失败，请重新录音。");
        }
        sent += count;
    }
    const auto length = esp_http_client_fetch_headers(handle);
    const auto status = esp_http_client_get_status_code(handle);
    if (length < 0 || length > kMaxResponse || status < 100) {
        return std::unexpected("库存服务器响应不可用。");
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
    return office_usb::EnterpriseEnabled() && !ReadProfile().address.empty();
}

std::expected<std::string, std::string> Configure(std::string address, std::string model, bool clear) {
    if (!office_usb::EnterpriseEnabled()) {
        return std::unexpected("请先长按停止键切到办公模式。");
    }
    if (!address.empty() && address.back() == '/') {
        address.pop_back();
    }
    if ((!address.empty() && !ValidAddress(address)) || !ValidModel(model)) {
        return std::unexpected("请填写企业 HTTPS 地址及有效的型号。");
    }
    Profile profile;
    {
        std::lock_guard lock(mutex);
        if (office_usb::RecordingBusy()) {
            return std::unexpected("请等本次录音查询结束再改设置。");
        }
        Settings settings(kNamespace, true);
        if (clear) {
            settings.EraseKey("profile");
            pending_selection.clear();
            return "已清除办公 Wi-Fi 地址。";
        }
        profile = ReadProfile();
        if (address.empty()) {
            address = profile.address;
        }
        if (address.empty()) {
            return std::unexpected("请填写企业 HTTPS 地址。");
        }
        if (profile.address != address) {
            profile = {std::move(address), "", NewCredential()};
            if (profile.credential.empty()) {
                return std::unexpected("无法生成办公设备凭据。");
            }
        }
        if (!model.empty()) {
            profile.model = std::move(model);
        }
        pending_selection.clear();
        settings.SetString("profile", profile.address + '\n' + profile.model + '\n' + profile.credential);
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
                            {json.get(), std::string_view(json.get()).size()});
    if (!reply) {
        return "地址已保存。" + reply.error();
    }
    const auto* root = reply->get();
    if (Field(root, "protocol_version") != "0.1.0-device.draft.1") {
        return std::unexpected("办公设备登记响应版本不符。");
    }
    const auto status = Field(root, "status");
    if (status == "approved") {
        return "办公 Wi-Fi 已获批准。USB 未连接时可用 BOOT 查库存。";
    }
    if (status == "revoked") {
        return "办公设备已被撤销，请联系管理员。";
    }
    const auto id = Field(root, "device_id");
    if (status == "pending" && id.size() == 32) {
        return "设备已登记，请批准编号后八位 " + std::string(id.substr(24)) + " 的办公小智。";
    }
    return std::unexpected("办公设备登记响应无效。");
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
    if (profile.address.empty() || !WifiManager::GetInstance().IsConnected()) {
        return {"办公 Wi-Fi 库存入口不可用，请检查设置。", {}};
    }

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
    return {std::string(answer) + "\n识别：" + std::string(transcript),
            ValidId(speech_id) ? std::string(speech_id) : std::string()};
}

void PlayAnswer(const std::string& speech_id, uint32_t playback_generation) {
    auto& audio = Application::GetInstance().GetAudioService();
    if (!ValidId(speech_id) || !office_usb::EnterpriseEnabled() ||
        audio.PlaybackGeneration() != playback_generation) {
        return;
    }
    Profile profile;
    {
        std::lock_guard lock(mutex);
        profile = ReadProfile();
    }
    if (profile.address.empty() || Board::GetInstance().GetAudioCodec()->output_sample_rate() != 24000) {
        return;
    }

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
        return;
    }
    const auto handle = http.get();
    esp_http_client_set_header(handle, "X-Inventory-Speech", speech_id.c_str());
    if (esp_http_client_open(handle, 0) != ESP_OK) {
        return;
    }
    int64_t remaining = esp_http_client_fetch_headers(handle);
    if (!pcm_reply || esp_http_client_get_status_code(handle) != 200 ||
        remaining <= 0 || remaining > 30 * 24000 * 2 || remaining % 2 != 0) {
        return;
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
                return;
            }
            filled += count;
        }
        if (!audio.EnqueueLocalPcm(std::move(chunk), playback_generation)) {
            return;
        }
        remaining -= bytes;
    }
    while (!audio.IsPlaybackIdle() && office_usb::EnterpriseEnabled() &&
           audio.PlaybackGeneration() == playback_generation && esp_timer_get_time() < deadline) {
        vTaskDelay(pdMS_TO_TICKS(20));
    }
}

}  // namespace office_inventory

#endif
