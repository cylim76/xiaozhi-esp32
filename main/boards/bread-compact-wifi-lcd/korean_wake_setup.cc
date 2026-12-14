#include "korean_wake_setup.h"

#ifdef CONFIG_BILINGUAL_WAKE_WORD

#include <algorithm>
#include <array>
#include <memory>
#include <mutex>
#include <new>
#include <string>
#include <vector>

#include <cJSON.h>
#include <esp_crt_bundle.h>
#include <esp_http_client.h>
#include <esp_log.h>
#include <esp_timer.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <nvs.h>

#include "application.h"
#include "audio/wake_words/korean_wake_template.h"
#include "settings.h"

namespace {
constexpr char kPath[] = "/api/wake/korean";
constexpr char kSettings[] = "ko_wake_api";
constexpr char kTag[] = "KoreanWakeSetup";
constexpr int kPending = 202;
constexpr int kRequestTimeoutMs = 12000;
using Json = std::unique_ptr<cJSON, decltype(&cJSON_Delete)>;

bool AsciiToken(std::string_view value, std::string_view extra = "") {
    return !value.empty() && std::all_of(value.begin(), value.end(), [extra](char c) {
        return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
               (c >= '0' && c <= '9') || extra.find(c) != std::string_view::npos;
    });
}

bool HttpsOrigin(std::string_view url) {
    if (!url.starts_with("https://") || url.size() > 168) {
        return false;
    }
    url.remove_prefix(8);
    const auto colon = url.find(':');
    const auto host = url.substr(0, colon);
    if (!AsciiToken(host, "-.") || host.front() == '.' || host.back() == '.') {
        return false;
    }
    if (colon == std::string_view::npos) {
        return true;
    }
    const auto port = url.substr(colon + 1);
    return !port.empty() && port.size() <= 5 && std::all_of(port.begin(), port.end(), [](char c) {
        return c >= '0' && c <= '9';
    });
}

std::string Field(const cJSON* json, const char* key) {
    const auto* value = cJSON_GetObjectItemCaseSensitive(json, key);
    return cJSON_IsString(value) ? value->valuestring : "";
}

struct Response {
    int status = 0;
    std::string body;
    bool overflowed = false;
    size_t limit = 3072;
};

Response Request(const std::string& url, const std::string& token, const std::string& body = {}, size_t limit = 3072) {
    Response response;
    response.limit = limit;
    esp_http_client_config_t config{};
    config.url = url.c_str();
    config.method = body.empty() ? HTTP_METHOD_GET : HTTP_METHOD_POST;
    config.timeout_ms = kRequestTimeoutMs;
    config.disable_auto_redirect = true;
    config.crt_bundle_attach = esp_crt_bundle_attach;
    config.user_data = &response;
    config.event_handler = [](esp_http_client_event_t* event) -> esp_err_t {
        if (event->event_id == HTTP_EVENT_ON_DATA) {
            auto& response = *static_cast<Response*>(event->user_data);
            if (event->data_len < 0 || response.body.size() + event->data_len > response.limit) {
                response.overflowed = true;
                return ESP_ERR_INVALID_SIZE;
            }
            response.body.append(static_cast<const char*>(event->data), event->data_len);
        }
        return ESP_OK;
    };
    auto client = esp_http_client_init(&config);
    if (!client) {
        return response;
    }
    if (!token.empty()) {
        esp_http_client_set_header(client, "Authorization", ("Bearer " + token).c_str());
    }
    if (!body.empty()) {
        esp_http_client_set_header(client, "Content-Type", "application/json");
        esp_http_client_set_post_field(client, body.data(), body.size());
    }
    const esp_err_t result = esp_http_client_perform(client);
    if (result == ESP_OK && !response.overflowed) {
        response.status = esp_http_client_get_status_code(client);
    } else if (result != ESP_OK) {
        ESP_LOGW(kTag, "Model API HTTPS request failed: %s", esp_err_to_name(result));
    }
    esp_http_client_cleanup(client);
    return response;
}

std::string EncodeField(const char* key, const std::string& value) {
    Json json(cJSON_CreateObject(), cJSON_Delete);
    if (!json || !cJSON_AddStringToObject(json.get(), key, value.c_str())) {
        return {};
    }
    const std::unique_ptr<char, decltype(&cJSON_free)> text(cJSON_PrintUnformatted(json.get()), cJSON_free);
    return text ? text.get() : "";
}

bool StoreCredential(const std::string& url, const std::string& token) {
    nvs_handle_t nvs;
    if (nvs_open(kSettings, NVS_READWRITE, &nvs) != ESP_OK) {
        return false;
    }
    auto result = nvs_set_str(nvs, "auth", (url + "\n" + token).c_str());
    if (result == ESP_OK) {
        result = nvs_commit(nvs);
    }
    nvs_close(nvs);
    return result == ESP_OK;
}

struct Setup {
    std::mutex mutex;
    std::string url, token, phrase;
    std::vector<uint8_t> draft;
    const char* state = "idle";
    const char* message = "";
    bool busy = false;
    bool generating = false;
    bool worker_active = false;
    bool trial_started = false;
    std::shared_ptr<const std::string> preview;
    bool draft_calibrated = false;
    bool recording = false;
    std::string calibration_phrase;
    size_t samples_recorded = 0;
    std::array<KoreanWakeTemplate::Sample, KoreanWakeTemplate::kCalibrationSamples> samples;

    Setup() {
        const auto auth = Settings(kSettings).GetString("auth");
        const auto separator = auth.find('\n');
        if (separator != std::string::npos) {
            url = auth.substr(0, separator);
            token = auth.substr(separator + 1);
        }
    }
};

Setup& Config() {
    static Setup config;
    return config;
}

void ClearCalibration(Setup& config) {
    config.samples.fill({});
    config.samples_recorded = 0;
    config.calibration_phrase.clear();
    config.recording = false;
}

void ClearDraft(Setup& config) {
    ClearCalibration(config);
    std::fill(config.draft.begin(), config.draft.end(), 0);
    config.draft.clear();
    config.phrase.clear();
    config.preview.reset();
    config.trial_started = false;
    config.draft_calibrated = false;
}

void FinishJob(const char* state, const char* message, std::string phrase = {}, std::vector<uint8_t> draft = {},
               std::shared_ptr<const std::string> preview = {}) {
    auto& config = Config();
    std::lock_guard lock(config.mutex);
    if (!config.busy) {
        return;
    }
    ClearDraft(config);
    config.state = state;
    config.message = message;
    config.phrase = std::move(phrase);
    config.draft = std::move(draft);
    config.preview = std::move(preview);
    config.busy = false;
    config.generating = false;
}

bool CalibrationPending(const Setup& config) {
    return !config.calibration_phrase.empty();
}

std::string CurrentPhrase(const Setup& config, const AudioService& audio) {
    if (CalibrationPending(config)) {
        return config.calibration_phrase;
    }
    if (!config.phrase.empty()) {
        return config.phrase;
    }
    const auto words = audio.GetWakeWords();
    const auto active = std::find_if(words.begin(), words.end(), [](const auto& word) {
        return word != "오픈클로" && KoreanWakeTemplate::IsValidName(word);
    });
    return active == words.end() ? std::string{} : *active;
}

bool GenerationPending() {
    auto& config = Config();
    std::lock_guard lock(config.mutex);
    return config.generating;
}

void FinishRecording(Setup& config, AudioService& audio) {
    if (!config.recording) {
        return;
    }
    const auto result = audio.GetKoreanWakeTrialResult();
    if (result == KoreanWakeTrialResult::Listening) {
        return;
    }
    config.recording = false;
    const bool recorded = result == KoreanWakeTrialResult::Recorded &&
        audio.ReadKoreanWakeSample(config.samples[config.samples_recorded]);
    audio.ClearKoreanWakeTrial();
    if (!recorded) {
        config.state = "calibration_retry";
        config.message = "这遍没有录清楚，请再录一遍。";
        return;
    }
    ++config.samples_recorded;
    if (config.samples_recorded < config.samples.size()) {
        config.state = "calibration_step";
        config.message = "已录下，请继续录下一遍。";
        return;
    }
    std::vector<uint8_t> model(KoreanWakeTemplate::kModelBytes);
    const auto calibration = KoreanWakeTemplate::MakeCalibratedModel(config.samples, model);
    if (!calibration.ready) {
        const auto& distances = calibration.distances;
        ESP_LOGI(kTag, "CALIBRATION rejected: distances=%u,%u,%u", distances[0], distances[1], distances[2]);
        config.state = "calibration_retry";
        if (calibration.sample_to_retry < config.samples.size()) {
            config.samples_recorded = 0;
            for (size_t index = 0; index < config.samples.size(); ++index) {
                if (index != calibration.sample_to_retry) {
                    config.samples[config.samples_recorded++] = config.samples[index];
                }
            }
            config.samples.back().fill(0);
            config.message = "已保留接近的两遍，请再录一遍。";
        } else {
            config.samples.fill({});
            config.samples_recorded = 0;
            config.message = "三遍读音差异较大，请用同样的语速重新录三遍。";
        }
        return;
    }
    config.samples.fill({});
    if (config.phrase != config.calibration_phrase) {
        config.preview.reset();
    }
    config.phrase = std::move(config.calibration_phrase);
    config.calibration_phrase.clear();
    std::fill(config.draft.begin(), config.draft.end(), 0);
    config.draft = std::move(model);
    config.draft_calibrated = true;
    ESP_LOGI(kTag, "CALIBRATION model ready: samples=%u cutoff=%u",
             static_cast<unsigned>(config.samples_recorded), static_cast<unsigned>(config.draft[7]));
    config.state = "ready";
    config.message = "校准完成。请点「试说」，再说一遍验证。";
}

void Pair(std::string url, const std::string& code) {
    const auto response = Request(url + "/v1/pair", {}, EncodeField("code", code));
    Json json(cJSON_ParseWithLength(response.body.data(), response.body.size()), cJSON_Delete);
    auto token = Field(json.get(), "token");
    if (response.status != 200 || token.size() != 43 || !AsciiToken(token, "-_")) {
        FinishJob("failed", response.status == 401 ? "配对码无效或已过期。" : "无法连接模型服务，请确认 HTTPS 地址。");
        return;
    }
    if (!StoreCredential(url, token)) {
        FinishJob("failed", "配对成功，但设备无法保存凭据，请生成新配对码后重试。");
        return;
    }
    {
        auto& config = Config();
        std::lock_guard lock(config.mutex);
        config.url = std::move(url);
        config.token = std::move(token);
    }
    FinishJob("idle", "已配对。");
}

void Generate(const std::string& url, const std::string& token, std::string phrase) {
    if (!GenerationPending()) {
        return;
    }
    const auto jobs = url + "/v1/jobs";
    const auto payload = EncodeField("name", phrase);
    auto response = Request(jobs, token, payload);
    if (response.status <= 0 && !response.overflowed) {
        // The service reuses a running or ready job for the same paired device and phrase.
        ESP_LOGW(kTag, "Retrying model submission after a connection failure");
        vTaskDelay(pdMS_TO_TICKS(400));
        if (!GenerationPending()) {
            return;
        }
        response = Request(jobs, token, payload);
    }
    if (response.status <= 0 && !response.overflowed) {
        FinishJob("failed", "连接模型服务器超时或中断，请稍后重试。");
        return;
    }
    Json json(cJSON_ParseWithLength(response.body.data(), response.body.size()), cJSON_Delete);
    const auto id = Field(json.get(), "id");
    if ((response.status != 200 && response.status != kPending) || id.size() != 32 || !AsciiToken(id)) {
        FinishJob("failed", response.status == 401 ? "配对已失效，请重新配对。" :
                  response.status == 429 ? "模型服务正忙，请稍后重试。" : "无法提交生成请求。");
        return;
    }

    const auto endpoint = jobs + "/" + id;
    const auto deadline = esp_timer_get_time() + 120'000'000;
    while (GenerationPending() && esp_timer_get_time() < deadline) {
        response = Request(endpoint, token);
        json.reset(cJSON_ParseWithLength(response.body.data(), response.body.size()));
        const auto state = Field(json.get(), "state");
        if (response.status == 200 && state == "ready" && Field(json.get(), "phrase") == phrase) {
            if (!GenerationPending()) {
                return;
            }
            response = Request(endpoint + "/model", token);
            std::vector<uint8_t> model(response.body.begin(), response.body.end());
            if (response.status == 200 && KoreanWakeTemplate::IsValidModel(model)) {
                if (!GenerationPending()) {
                    return;
                }
                auto audio = Request(endpoint + "/preview", token, {}, 32768);
                auto preview = audio.status == 200 && !audio.body.empty()
                    ? std::make_shared<const std::string>(std::move(audio.body)) : nullptr;
                FinishJob("ready", "模型已准备好，请试说。", std::move(phrase), std::move(model), std::move(preview));
            } else {
                FinishJob("failed", "模型下载失败或格式有误。");
            }
            return;
        }
        if (response.status == 200 && state == "failed") {
            FinishJob("failed", "模型未通过生成服务检查，请换个词或稍后重试。");
            return;
        }
        if (response.status == 401 || response.status == 404) {
            FinishJob("failed", "模型任务已失效，请重新生成。");
            return;
        }
        vTaskDelay(pdMS_TO_TICKS(2000));
    }
    FinishJob("failed", "生成超时，请稍后重试。");
}

struct Job {
    bool pair;
    std::string url, token, text;
};

void RunJob(void* argument) {
    {
        std::unique_ptr<Job> job(static_cast<Job*>(argument));
        if (job->pair) {
            Pair(std::move(job->url), job->text);
        } else {
            Generate(job->url, job->token, std::move(job->text));
        }
    }
    {
        auto& config = Config();
        std::lock_guard lock(config.mutex);
        config.worker_active = false;
    }
    vTaskDelete(nullptr);
}

esp_err_t Reply(httpd_req_t* req, std::string_view text) {
    httpd_resp_set_type(req, "application/json; charset=utf-8");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    return httpd_resp_send(req, text.data(), text.size());
}

esp_err_t Error(httpd_req_t* req, const char* message) {
    httpd_resp_set_status(req, "400 Bad Request");
    return Reply(req, EncodeField("error", message));
}

esp_err_t Preview(httpd_req_t* req) {
    auto& config = Config();
    std::shared_ptr<const std::string> audio;
    {
        std::lock_guard lock(config.mutex);
        audio = config.preview;
    }
    if (!audio) {
        return Error(req, "当前没有可试听的合成语音。");
    }
    httpd_resp_set_type(req, "audio/mpeg");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    return httpd_resp_send(req, audio->data(), audio->size());
}

esp_err_t Status(httpd_req_t* req) {
    Json json(cJSON_CreateObject(), cJSON_Delete);
    if (!json) {
        return ESP_ERR_NO_MEM;
    }
    {
        auto& config = Config();
        std::lock_guard lock(config.mutex);
        auto& audio = Application::GetInstance().GetAudioService();
        FinishRecording(config, audio);
        cJSON_AddBoolToObject(json.get(), "paired", !config.token.empty());
        cJSON_AddStringToObject(json.get(), "url", config.url.c_str());
        cJSON_AddStringToObject(json.get(), "phrase", CurrentPhrase(config, audio).c_str());
        cJSON_AddBoolToObject(json.get(), "has_draft", !config.draft.empty() || CalibrationPending(config));
        cJSON_AddBoolToObject(json.get(), "generating", config.generating);
        cJSON_AddNumberToObject(json.get(), "recorded", config.samples_recorded);
        cJSON_AddBoolToObject(json.get(), "preview", config.preview != nullptr);
        cJSON_AddBoolToObject(json.get(), "calibrated", config.draft_calibrated);
        const char* state = config.state;
        const char* message = config.message;
        if (config.trial_started) {
            const auto result = audio.GetKoreanWakeTrialResult();
            if (result == KoreanWakeTrialResult::Matched) {
                state = "matched";
                message = "试说成功，可以保存。";
            } else if (result == KoreanWakeTrialResult::NoSpeech) {
                state = "timeout";
                message = "这遍没有采到完整的声音。等到试说提示出现，再说一遍。";
            } else if (result == KoreanWakeTrialResult::TimedOut) {
                state = "timeout";
                message = config.draft_calibrated ? "听到了声音，但没有匹配上板上校准模型。" :
                    "听到了声音，但没有匹配上在线模型。可以试试录三遍校准。";
            }
        }
        cJSON_AddStringToObject(json.get(), "state", state);
        cJSON_AddStringToObject(json.get(), "message", message);
    }
    const std::unique_ptr<char, decltype(&cJSON_free)> body(cJSON_PrintUnformatted(json.get()), cJSON_free);
    return body ? Reply(req, body.get()) : ESP_ERR_NO_MEM;
}

esp_err_t Update(httpd_req_t* req) {
    // A JSON POST from the settings UI includes this header. Cross-origin forms cannot set it.
    char source[2]{};
    if (httpd_req_get_hdr_value_str(req, "X-Xiaozhi-Wake", source, sizeof(source)) != ESP_OK ||
        source[0] != '1' || req->content_len == 0 || req->content_len > 4352) {
        return Error(req, "请求无效。");
    }
    std::string body(req->content_len, '\0');
    size_t received = 0;
    while (received < body.size()) {
        const int bytes = httpd_req_recv(req, body.data() + received, body.size() - received);
        if (bytes <= 0) {
            return ESP_FAIL;
        }
        received += bytes;
    }
    Json json(cJSON_ParseWithLength(body.data(), body.size()), cJSON_Delete);
    const auto action = Field(json.get(), "action");
    auto& config = Config();
    auto& app = Application::GetInstance();
    auto& audio = app.GetAudioService();
    {
        std::lock_guard lock(config.mutex);
        FinishRecording(config, audio);
        if ((config.busy && action != "cancel_generate") || config.recording) {
            return Error(req, "正在处理，请稍候。");
        }
        if (action == "cancel_generate") {
            if (config.generating) {
                config.busy = false;
                config.generating = false;
                config.state = "idle";
                config.message = "已退出在线生成，可以直接在板上录三遍。";
            }
        } else if (action == "pair" || action == "generate") {
            if (config.worker_active) {
                return Error(req, "上一轮在线请求正在结束，可以先进行板上校准。");
            }
            auto job = std::unique_ptr<Job>(new (std::nothrow) Job{});
            if (!job) {
                return ESP_ERR_NO_MEM;
            }
            job->pair = action == "pair";
            if (job->pair) {
                job->url = Field(json.get(), "url");
                if (job->url.ends_with('/')) {
                    job->url.pop_back();
                }
                job->text = Field(json.get(), "code");
                if (!HttpsOrigin(job->url) || job->text.size() != 8 ||
                    job->text.find_first_not_of("0123456789") != std::string::npos) {
                    return Error(req, "请输入 HTTPS 服务地址和 8 位配对码。");
                }
            } else {
                job->url = config.url;
                job->token = config.token;
                job->text = Field(json.get(), "phrase");
                if (job->token.empty() || !KoreanWakeTemplate::IsValidName(job->text)) {
                    return Error(req, "请先配对，再输入 2–8 个韩字的唤醒词。");
                }
            }
            auto* pending = job.release();
            if (xTaskCreate(RunJob, "ko_wake_api", 8192, pending, 3, nullptr) != pdPASS) {
                delete pending;
                return Error(req, "暂时无法启动模型任务。");
            }
            audio.ClearKoreanWakeTrial();
            ClearDraft(config);
            config.worker_active = true;
            config.busy = true;
            config.generating = action == "generate";
            config.state = "busy";
            config.message = action == "pair" ? "正在配对…" : "正在生成模型…";
        } else if (action == "calibrate") {
            auto phrase = Field(json.get(), "phrase");
            if (phrase.empty()) {
                phrase = CurrentPhrase(config, audio);
            }
            if (!KoreanWakeTemplate::IsValidName(phrase)) {
                return Error(req, "请先输入韩语唤醒词。");
            }
            if (app.GetDeviceState() != kDeviceStateIdle || app.IsMicrophoneStandby() ||
                !audio.StartKoreanWakeCapture()) {
                return Error(req, "请启用韩语唤醒，让机器人回到待唤醒，再开始录音校准。");
            }
            if (config.calibration_phrase != phrase) {
                ClearCalibration(config);
            }
            config.calibration_phrase = std::move(phrase);
            config.trial_started = false;
            config.recording = true;
            config.state = "recording";
            config.message = "请用平时的语速说一遍唤醒词。";
        } else if (action == "cancel_calibration") {
            if (!CalibrationPending(config)) {
                return Error(req, "当前没有进行中的校准。");
            }
            audio.ClearKoreanWakeTrial();
            ClearCalibration(config);
            config.state = config.draft.empty() ? "idle" : "ready";
            config.message = "已取消本次校准。";
        } else if (action == "listen") {
            if (CalibrationPending(config)) {
                return Error(req, "请录完三遍，或取消校准后再试说。");
            }
            if (config.draft.empty() || app.GetDeviceState() != kDeviceStateIdle || app.IsMicrophoneStandby() ||
                !audio.StartKoreanWakeTrial(config.draft)) {
                return Error(req, "请先启用韩语唤醒，让机器人回到待唤醒，再开始试说。");
            }
            config.trial_started = true;
            config.state = "listening";
            config.message = config.draft_calibrated ? "正在测试板上校准模型，请说一遍唤醒词。" :
                "正在测试在线模型，请说一遍唤醒词。";
            ESP_LOGI(kTag, "CUSTOM_TRIAL model=%s cutoff=%u", config.draft_calibrated ? "calibrated" : "online",
                     static_cast<unsigned>(config.draft[7]));
        } else if (action == "save" || action == "default" || action == "saved") {
            const bool save = action == "save";
            if (save && (!config.trial_started || audio.GetKoreanWakeTrialResult() != KoreanWakeTrialResult::Matched)) {
                return Error(req, "请先完成试说。");
            }
            const char* error = audio.ConfigureKoreanWake(save ? std::string_view(config.phrase) : std::string_view{},
                save ? std::span<const uint8_t>(config.draft) : std::span<const uint8_t>{}, action != "default");
            if (error) {
                return Error(req, error);
            }
            audio.ClearKoreanWakeTrial();
            ClearDraft(config);
            config.state = "idle";
            config.message = action == "default" ? "已恢复韩语默认词。" : "已启用韩语自定义词。";
        } else {
            return Error(req, "未知操作。");
        }
    }
    return Status(req);
}
}  // namespace

bool RegisterKoreanWakeSetup(httpd_handle_t server) {
    const httpd_uri_t status{.uri = kPath, .method = HTTP_GET, .handler = Status, .user_ctx = nullptr};
    const httpd_uri_t update{.uri = kPath, .method = HTTP_POST, .handler = Update, .user_ctx = nullptr};
    const httpd_uri_t preview{.uri = "/api/wake/korean/preview", .method = HTTP_GET, .handler = Preview, .user_ctx = nullptr};
    return httpd_register_uri_handler(server, &status) == ESP_OK &&
           httpd_register_uri_handler(server, &update) == ESP_OK &&
           httpd_register_uri_handler(server, &preview) == ESP_OK;
}
#endif
