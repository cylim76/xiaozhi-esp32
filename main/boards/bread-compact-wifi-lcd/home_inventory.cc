#include "home_inventory.h"

#include "board.h"
#include "mcp_server.h"
#include "settings.h"

#include <esp_log.h>
#include <esp_random.h>
#include <esp_timer.h>
#include <freertos/FreeRTOS.h>
#include <freertos/queue.h>
#include <freertos/task.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <charconv>
#include <cstdint>
#include <mutex>
#include <new>
#include <string_view>
#include <utility>

namespace home_inventory {
namespace {

constexpr char kTag[] = "HomeInventory";
constexpr char kNamespace[] = "home_inventory";
constexpr char kEnrollPath[] = "/api/devices/register";
constexpr char kInventoryPath[] = "/api/home-demo/inventory";
constexpr int kToolConnection = 5;
constexpr int kSetupConnection = 6;
constexpr size_t kMaxResponse = 4096;

struct Profile {
    std::string address;
    std::string credential;
};

struct Enrollment {
    std::string status;
    std::string short_id;
};

std::mutex profile_mutex;

bool AsciiAlnum(unsigned char c) {
    return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9');
}

std::expected<std::string, std::string> NormalizeAddress(std::string address) {
    if (address.empty()) {
        return address;
    }
    if (address.back() == '/') {
        address.pop_back();
    }
    const size_t prefix = address.starts_with("https://") ? 8 : 7;
    if ((!address.starts_with("https://") && !address.starts_with("http://")) ||
        address.size() <= prefix || address.size() > 160) {
        return std::unexpected("请填写完整的 HTTP 或 HTTPS 服务器地址。");
    }
    const auto endpoint = std::string_view(address).substr(prefix);
    const auto colon = endpoint.find(':');
    const auto hostname = endpoint.substr(0, colon);
    if (hostname.empty() || !AsciiAlnum(hostname.front()) || !AsciiAlnum(hostname.back()) ||
        !std::all_of(hostname.begin(), hostname.end(), [](unsigned char c) {
            return AsciiAlnum(c) || c == '.' || c == '-';
        })) {
        return std::unexpected("请填写服务器域名或 IPv4 地址，可附带端口。");
    }
    if (colon != std::string_view::npos) {
        const auto port = endpoint.substr(colon + 1);
        unsigned int number = 0;
        const auto [end, error] = std::from_chars(port.data(), port.data() + port.size(), number);
        if (error != std::errc{} || end != port.data() + port.size() || number == 0 || number > 65535) {
            return std::unexpected("服务器端口应为 1 至 65535。");
        }
    }
    return address;
}

Profile ReadProfile() {
    Settings settings(kNamespace);
    const auto saved = settings.GetString("profile");
    const auto split = saved.find('\n');
    if (split == std::string::npos) {
        return {};
    }
    auto address = NormalizeAddress(saved.substr(0, split));
    auto token = saved.substr(split + 1);
    if (!address || address->empty() || token.size() != 43 ||
        !std::all_of(token.begin(), token.end(), [](unsigned char c) {
            return AsciiAlnum(c) || c == '-' || c == '_';
        })) {
        return {};
    }
    return {std::move(*address), std::move(token)};
}

std::string NewCredential() {
    std::array<unsigned char, 32> random;
    std::array<unsigned char, 45> encoded;
    esp_fill_random(random.data(), random.size());
    size_t size = 0;
    if (mbedtls_base64_encode(encoded.data(), encoded.size(), &size, random.data(), random.size()) != 0 ||
        size != 44) {
        return {};
    }
    std::string credential(reinterpret_cast<const char*>(encoded.data()), 43);
    std::replace(credential.begin(), credential.end(), '+', '-');
    std::replace(credential.begin(), credential.end(), '/', '_');
    return credential;
}

const cJSON* Field(const cJSON* object, const char* name) {
    return cJSON_GetObjectItemCaseSensitive(object, name);
}

std::string_view String(const cJSON* value) {
    return cJSON_IsString(value) ? std::string_view(value->valuestring) : std::string_view{};
}

std::expected<CJsonUniquePtr, std::string> Post(const Profile& profile, const char* path,
                                              const cJSON* payload, int connection) {
    CJsonStringUniquePtr data(cJSON_PrintUnformatted(payload));
    auto* network = Board::GetInstance().GetNetwork();
    if (!data || network == nullptr) {
        return std::unexpected("小智暂时无法连接库存服务器。");
    }
    auto http = network->CreateHttp(connection);
    if (!http) {
        return std::unexpected("无法创建库存连接，请稍后重试。");
    }
    const int64_t deadline = esp_timer_get_time() + 4'000'000;
    http->SetTimeout(2500);
    http->SetHeader("Accept", "application/json");
    http->SetHeader("Content-Type", "application/json");
    http->SetHeader("Authorization", "Bearer " + profile.credential);
    http->SetContent(std::string(data.get()));
    if (!http->Open("POST", profile.address + path)) {
        return std::unexpected("连接库存服务器失败，请检查地址和网络。");
    }
    const auto status = http->GetStatusCode();
    if (!status || *status != 200 || http->GetBodyLength() > kMaxResponse) {
        http->Close();
        if (status && *status == 403) {
            return std::unexpected("请到 Server 管理后台批准小智并开启家庭模拟库存。");
        }
        if (status && *status == 404) {
            return std::unexpected("服务器缺少家庭库存接口或设备授权尚未开启。");
        }
        return std::unexpected("服务器暂时无法完成库存操作。");
    }
    std::array<char, 512> chunk;
    std::string body;
    while (esp_timer_get_time() < deadline) {
        const auto size = http->Read(chunk.data(), chunk.size());
        if (!size) {
            break;
        }
        const auto count = static_cast<size_t>(*size);
        if (count > chunk.size() || count > kMaxResponse - body.size()) {
            break;
        }
        if (count == 0) {
            http->Close();
            CJsonUniquePtr parsed(cJSON_ParseWithOpts(body.c_str(), nullptr, true));
            if (!cJSON_IsObject(parsed.get())) {
                return std::unexpected("库存服务器返回了无效的数据。");
            }
            return parsed;
        }
        body.append(chunk.data(), count);
    }
    http->Close();
    return std::unexpected("库存服务器响应超时或过大。");
}

std::expected<Enrollment, std::string> Enroll(const Profile& profile, int connection) {
    CJsonUniquePtr payload(cJSON_CreateObject());
    const auto uuid = Board::GetInstance().GetUuid();
    const auto name = "家用小智 " + uuid.substr(uuid.size() > 8 ? uuid.size() - 8 : 0);
    if (!payload || !cJSON_AddStringToObject(payload.get(), "machine_name", name.c_str())) {
        return std::unexpected("无法准备小智设备登记。");
    }
    const auto result = Post(profile, kEnrollPath, payload.get(), connection);
    if (!result) {
        return std::unexpected(result.error());
    }
    const auto* root = result->get();
    const auto state = String(Field(root, "status"));
    const auto identity = String(Field(root, "device_id"));
    if (String(Field(root, "protocol_version")) != "0.1.0-device.draft.1" ||
        identity.size() != 32 || (state != "pending" && state != "approved" && state != "revoked") ||
        !std::all_of(identity.begin(), identity.end(), [](unsigned char c) { return std::isxdigit(c); })) {
        return std::unexpected("服务器的设备授权响应无效。");
    }
    return Enrollment{std::string(state), std::string(identity.substr(24))};
}

ToolResult Lookup(const PropertyList& arguments) {
    auto model = arguments["model_number"].value<std::string>();
    std::erase_if(model, [](unsigned char c) { return std::isspace(c); });
    std::transform(model.begin(), model.end(), model.begin(), [](unsigned char c) { return std::toupper(c); });
    const auto view = arguments["view"].value<std::string>();
    if ((model != "DEMO-100" && model != "DEMO100") || (view != "locations" && view != "packing")) {
        return std::unexpected("家庭模拟库存只支持 DEMO-100 的垛位或装箱数量查询。");
    }
    Profile profile;
    {
        std::lock_guard lock(profile_mutex);
        profile = ReadProfile();
    }
    if (profile.address.empty()) {
        return std::unexpected("请先在小智网页的设置中填写库存服务器地址。");
    }
    const auto enrollment = Enroll(profile, kToolConnection);
    if (!enrollment) {
        return std::unexpected(enrollment.error());
    }
    if (enrollment->status != "approved") {
        return std::unexpected("请在 Server 管理后台授权小智设备 " + enrollment->short_id + "。");
    }
    CJsonUniquePtr payload(cJSON_CreateObject());
    if (!payload || !cJSON_AddStringToObject(payload.get(), "model_number", "DEMO-100") ||
        !cJSON_AddStringToObject(payload.get(), "view", view.c_str())) {
        return std::unexpected("无法准备库存查询。");
    }
    const auto result = Post(profile, kInventoryPath, payload.get(), kToolConnection);
    if (!result) {
        return std::unexpected(result.error());
    }
    const auto* root = result->get();
    const auto answer = String(Field(root, "answer"));
    if (String(Field(root, "protocol_version")) != "0.1.0-xiaozhi-home.draft.1" ||
        String(Field(root, "source")) != "demo_fixture" || !answer.starts_with("模拟库存：") ||
        answer.size() > 2048) {
        return std::unexpected("服务器未提供兼容的家庭模拟库存数据。");
    }
    return std::string(answer);
}

void RunWorker(void* handle) {
    const auto queue = static_cast<QueueHandle_t>(handle);
    while (true) {
        std::function<void()>* job = nullptr;
        if (xQueueReceive(queue, &job, portMAX_DELAY) == pdPASS) {
            const std::unique_ptr<std::function<void()>> work(job);
            (*work)();
        }
    }
}

}  // namespace

std::string ServerAddress() {
    std::lock_guard lock(profile_mutex);
    return ReadProfile().address;
}

std::expected<std::string, std::string> SaveAndConnect(std::string address) {
    auto normalized = NormalizeAddress(std::move(address));
    if (!normalized) {
        return std::unexpected(normalized.error());
    }
    Profile profile;
    {
        std::lock_guard lock(profile_mutex);
        profile = ReadProfile();
        Settings settings(kNamespace, true);
        if (normalized->empty()) {
            settings.EraseKey("profile");
            return "已清除库存服务器地址。";
        }
        if (profile.address != *normalized) {
            profile = {std::move(*normalized), NewCredential()};
            if (profile.credential.empty()) {
                return std::unexpected("无法生成设备凭据，请重试。");
            }
            settings.SetString("profile", profile.address + '\n' + profile.credential);
        }
    }
    const auto enrolled = Enroll(profile, kSetupConnection);
    if (!enrolled) {
        return "地址已保存。" + enrolled.error();
    }
    if (enrolled->status == "approved") {
        return "已连接并授权。请对小智说「查模拟库存 DEMO-100 在哪里」。";
    }
    if (enrolled->status == "revoked") {
        return "该设备授权已撤销，请联系管理员。";
    }
    return "已登记，设备编号后八位为 " + enrolled->short_id + "。请在 Server 管理后台批准。";
}

void RegisterTool() {
    auto queue = xQueueCreate(1, sizeof(std::function<void()>*));
    if (queue == nullptr || xTaskCreate(RunWorker, "home_inventory", 6144, queue, 3, nullptr) != pdPASS) {
        if (queue != nullptr) {
            vQueueDelete(queue);
        }
        ESP_LOGE(kTag, "Unable to start the home inventory worker");
        return;
    }
    const ToolExecutor executor = [queue](std::function<void()> work) {
        auto* pending = new (std::nothrow) std::function<void()>(std::move(work));
        if (pending == nullptr || xQueueSend(queue, &pending, 0) != pdPASS) {
            delete pending;
            return false;
        }
        return true;
    };
    McpServer::GetInstance().AddTool(
        "self.home_inventory.lookup",
        "在填写库存服务器地址后查询家庭模拟库存。仅支持 DEMO-100。view 为 locations 时查仓库和垛位，"
        "为 packing 时查可装箱数量。播报时说明是模拟库存。",
        PropertyList({Property("model_number", kPropertyTypeString).SetMaxLength(32),
                      Property("view", kPropertyTypeString, std::string("locations")).SetMaxLength(16)}),
        Lookup, executor);
}

}  // namespace home_inventory
