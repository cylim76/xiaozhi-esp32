#include "korean_wake_word.h"

#include <algorithm>
#include <cmath>
#include <new>

#include <esp_heap_caps.h>
#include <esp_log.h>
#include <esp_timer.h>
#include <frontend_util.h>
#include <nvs.h>
#include <tensorflow/lite/micro/micro_resource_variable.h>
#include <vector>

// Model and preprocessing are based on AgentDeck (MIT).
// See models/LICENSE-AgentDeck.txt for the copyright notice.
extern const uint8_t model_start[] asm("_binary_openclaw_wake_word_tflite_start");

namespace {
constexpr char kTag[] = "KoreanWake";
constexpr uint32_t kSampleRate = 16000;
constexpr size_t kFeatureChannels = 40;
constexpr size_t kFeatureSlices = 2;
constexpr size_t kArenaBytes = 256 * 1024;
constexpr size_t kVariableBytes = 32 * 1024;
constexpr uint8_t kScoreCutoff = 128;
constexpr size_t kConsecutiveScores = 5;
constexpr uint32_t kWarmupInferences = 50;
constexpr int64_t kDetectionCooldownUs = 1'000'000;
constexpr char kWakeNamespace[] = "wake_word";
constexpr char kKoreanKey[] = "ko_model";
constexpr size_t kRecordPrefix = 2;
}  // namespace

void KoreanWakeWord::HeapFree::operator()(uint8_t* ptr) const {
    heap_caps_free(ptr);
}

KoreanWakeWord::~KoreanWakeWord() {
    FrontendFreeStateContents(&frontend_);
}

bool KoreanWakeWord::Initialize() {
    const auto* model = tflite::GetModel(model_start);
    if (model->version() != TFLITE_SCHEMA_VERSION) {
        ESP_LOGE(kTag, "Unexpected model schema %lu", static_cast<unsigned long>(model->version()));
        return false;
    }
    const TfLiteStatus registered[] = {
        ops_.AddCallOnce(), ops_.AddVarHandle(), ops_.AddReadVariable(), ops_.AddAssignVariable(),
        ops_.AddConcatenation(), ops_.AddConv2D(), ops_.AddDepthwiseConv2D(),
        ops_.AddFullyConnected(), ops_.AddLogistic(), ops_.AddQuantize(),
        ops_.AddReshape(), ops_.AddSplitV(), ops_.AddStridedSlice(),
    };
    if (std::any_of(std::begin(registered), std::end(registered),
                    [](TfLiteStatus status) { return status != kTfLiteOk; })) {
        ESP_LOGE(kTag, "Could not register model operations");
        return false;
    }

    constexpr auto caps = MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT;
    arena_.reset(static_cast<uint8_t*>(heap_caps_aligned_alloc(16, kArenaBytes, caps)));
    variables_.reset(static_cast<uint8_t*>(heap_caps_aligned_alloc(16, kVariableBytes, caps)));
    if (!arena_ || !variables_) {
        ESP_LOGE(kTag, "Could not allocate the model arenas in PSRAM");
        return false;
    }
    auto* allocator = tflite::MicroAllocator::Create(variables_.get(), kVariableBytes);
    auto* resources = allocator ? tflite::MicroResourceVariables::Create(allocator, 20) : nullptr;
    if (!resources) {
        ESP_LOGE(kTag, "Could not initialize model state");
        return false;
    }
    interpreter_.reset(new (std::nothrow) tflite::MicroInterpreter(
        model, ops_, arena_.get(), kArenaBytes, resources));
    if (!interpreter_ || interpreter_->AllocateTensors() != kTfLiteOk) {
        ESP_LOGE(kTag, "Could not allocate model tensors");
        return false;
    }

    input_ = interpreter_->input(0);
    output_ = interpreter_->output(0);
    if (!input_ || input_->type != kTfLiteInt8 || input_->dims->size != 3 ||
        input_->dims->data[0] != 1 || input_->dims->data[1] != kFeatureSlices ||
        input_->dims->data[2] != kFeatureChannels || input_->params.scale <= 0 ||
        !output_ || output_->type != kTfLiteUInt8 || output_->bytes != 1) {
        ESP_LOGE(kTag, "Unexpected model tensor format");
        return false;
    }

    FrontendConfig config{};
    FrontendFillConfigWithDefaults(&config);
    config.window.size_ms = 30;
    config.window.step_size_ms = 10;
    config.filterbank.num_channels = kFeatureChannels;
    config.filterbank.lower_band_limit = 125;
    config.filterbank.upper_band_limit = 7500;
    config.noise_reduction.min_signal_remaining = 0.05f;
    config.pcan_gain_control.enable_pcan = 1;
    if (!FrontendPopulateState(&config, &frontend_, kSampleRate)) {
        ESP_LOGE(kTag, "Could not initialize the audio frontend");
        return false;
    }
    FrontendReset(&frontend_);
    LoadCustom();
    ready_ = true;
    ESP_LOGI(kTag, "MODEL_READY word=%s arena=%u cutoff=%u", kWord,
             static_cast<unsigned>(interpreter_->arena_used_bytes()),
             static_cast<unsigned>(kScoreCutoff));
    return true;
}

void KoreanWakeWord::Reset() {
    std::lock_guard lock(mutex_);
    ResetLocked();
}

void KoreanWakeWord::ResetLocked() {
    if (!ready_) {
        return;
    }
    slice_ = consecutive_ = warmup_ = 0;
    next_detection_us_ = 0;
    energy_total_ = energy_samples_ = 0;
    reset_on_feed_ = false;
    custom_model_.Reset();
    if (trial_model_) {
        trial_model_->Reset();
    }
    FrontendReset(&frontend_);
    ready_ = interpreter_->Reset() == kTfLiteOk;
    if (!ready_) {
        ESP_LOGE(kTag, "Could not reset the model");
    }
}

std::string KoreanWakeWord::Feed(std::span<const int16_t> pcm) {
    std::lock_guard lock(mutex_);
    if (reset_on_feed_) {
        ResetLocked();
    }
    if (!ready_) {
        return {};
    }
    while (!pcm.empty()) {
        size_t consumed = 0;
        const auto features = FrontendProcessSamples(&frontend_, pcm.data(), pcm.size(), &consumed);
        if (consumed == 0) {
            break;
        }
        if (custom_enabled_ || trial_model_) {
            for (auto sample : pcm.first(consumed)) {
                const int32_t value = sample;
                energy_total_ += value * value;
            }
            energy_samples_ += consumed;
        }
        pcm = pcm.subspan(consumed);
        if (features.size != kFeatureChannels) {
            continue;
        }
        if (custom_enabled_ || trial_model_) {
            const auto rms = static_cast<unsigned>(std::sqrt(static_cast<float>(energy_total_) / energy_samples_));
            energy_total_ = energy_samples_ = 0;
            const std::span<const uint16_t, kFeatureChannels> frame(features.values, kFeatureChannels);
            const auto now = esp_timer_get_time();
            if (trial_model_) {
                const bool accepted = now < trial_deadline_us_ &&
                    (trial_recording_ ? trial_model_->Capture(frame, rms, recorded_sample_) : trial_model_->Feed(frame, rms));
                if (accepted || now >= trial_deadline_us_) {
                    const auto metrics = trial_model_->GetTrialMetrics();
                    trial_result_ = KoreanWakeTrialResult::TimedOut;
                    if (accepted) {
                        trial_result_ = trial_recording_ ? KoreanWakeTrialResult::Recorded : KoreanWakeTrialResult::Matched;
                    } else if (!trial_recording_ && metrics.candidates == 0) {
                        trial_result_ = KoreanWakeTrialResult::NoSpeech;
                    }
                    if (trial_recording_) {
                        ESP_LOGI(kTag, "CALIBRATION %s background=%u peak=%u", accepted ? "recorded" : "timeout",
                                 metrics.background_rms, metrics.peak_rms);
                    } else {
                        ESP_LOGI(kTag, "CUSTOM_TRIAL %s background=%u peak=%u candidates=%u distance=%u cutoff=%u",
                                 accepted ? "matched" : "timeout", metrics.background_rms, metrics.peak_rms,
                                 metrics.candidates, metrics.best_distance, metrics.cutoff);
                    }
                    trial_model_->Clear();
                    trial_model_.reset();
                    trial_active_ = false;
                    ResetLocked();
                    return {};
                }
                continue;
            }
            const bool detected = custom_model_.Feed(frame, rms);
            if (detected && now >= next_detection_us_) {
                next_detection_us_ = now + kDetectionCooldownUs;
                ESP_LOGI(kTag, "CUSTOM_MATCH distance=%u", custom_model_.LastDistance());
                return custom_name_;
            }
            continue;
        }
        const float scale = 25.6f * input_->params.scale;
        for (size_t channel = 0; channel < kFeatureChannels; ++channel) {
            const auto value = std::lround(features.values[channel] / scale) + input_->params.zero_point;
            input_->data.int8[slice_ * kFeatureChannels + channel] =
                static_cast<int8_t>(std::clamp(value, -128L, 127L));
        }
        if (++slice_ < kFeatureSlices) {
            continue;
        }
        slice_ = 0;

        if (interpreter_->Invoke() != kTfLiteOk) {
            ESP_LOGE(kTag, "Model inference failed");
            ready_ = false;
            return {};
        }
        const auto now = esp_timer_get_time();
        const auto score = output_->data.uint8[0];
        if (warmup_ < kWarmupInferences) {
            ++warmup_;
            continue;
        }
        consecutive_ = score >= kScoreCutoff ? consecutive_ + 1 : 0;
        if (consecutive_ >= kConsecutiveScores && now >= next_detection_us_) {
            ESP_LOGI(kTag, "Korean wake word matched: %u/255", static_cast<unsigned>(score));
            next_detection_us_ = now + kDetectionCooldownUs;
            consecutive_ = 0;
            return kWord;
        }
    }
    return {};
}

std::string KoreanWakeWord::CurrentWord() const {
    std::lock_guard lock(mutex_);
    return custom_enabled_ ? custom_name_ : kWord;
}

bool KoreanWakeWord::StartTrial(std::span<const uint8_t> packet) {
    return KoreanWakeTemplate::IsValidModel(packet) && BeginTrial(packet, false);
}

bool KoreanWakeWord::StartCapture() {
    return BeginTrial({}, true);
}

bool KoreanWakeWord::BeginTrial(std::span<const uint8_t> packet, bool recording) {
    auto trial = std::unique_ptr<KoreanWakeTemplate>(new (std::nothrow) KoreanWakeTemplate());
    if (!trial) {
        return false;
    }
    if (!recording) {
        trial->SetModel(packet);
    }
    std::lock_guard lock(mutex_);
    const auto now = esp_timer_get_time();
    if (trial_model_ && now < trial_deadline_us_) {
        return false;
    }
    ClearTrialLocked();
    trial_model_ = std::move(trial);
    trial_active_ = true;
    trial_recording_ = recording;
    trial_result_ = KoreanWakeTrialResult::Listening;
    trial_deadline_us_ = now + 8'000'000;
    reset_on_feed_ = true;
    ESP_LOGI(kTag, "%s listening", recording ? "CALIBRATION" : "CUSTOM_TRIAL");
    return true;
}

bool KoreanWakeWord::ReadSample(std::span<uint8_t> sample) const {
    std::lock_guard lock(mutex_);
    if (trial_result_ != KoreanWakeTrialResult::Recorded || sample.size() != recorded_sample_.size()) {
        return false;
    }
    std::copy(recorded_sample_.begin(), recorded_sample_.end(), sample.begin());
    return true;
}

void KoreanWakeWord::ClearTrial() {
    std::lock_guard lock(mutex_);
    ClearTrialLocked();
}

void KoreanWakeWord::ClearTrialLocked() {
    if (trial_model_) {
        trial_model_->Clear();
        trial_model_.reset();
        reset_on_feed_ = true;
    }
    recorded_sample_.fill(0);
    trial_active_ = false;
    trial_recording_ = false;
    trial_deadline_us_ = 0;
    trial_result_ = KoreanWakeTrialResult::None;
}

KoreanWakeTrialResult KoreanWakeWord::GetTrialResult() const {
    std::lock_guard lock(mutex_);
    if (trial_result_ == KoreanWakeTrialResult::Listening && esp_timer_get_time() >= trial_deadline_us_) {
        if (!trial_recording_ && trial_model_ && trial_model_->GetTrialMetrics().candidates == 0) {
            return KoreanWakeTrialResult::NoSpeech;
        }
        return KoreanWakeTrialResult::TimedOut;
    }
    return trial_result_;
}

void KoreanWakeWord::LoadCustom() {
    nvs_handle_t nvs;
    if (nvs_open(kWakeNamespace, NVS_READONLY, &nvs) != ESP_OK) {
        return;
    }
    size_t size = 0;
    auto result = nvs_get_blob(nvs, kKoreanKey, nullptr, &size);
    const auto minimum = kRecordPrefix + KoreanWakeTemplate::kModelBytes;
    if (result != ESP_OK || size <= minimum || size > minimum + KoreanWakeTemplate::kMaxNameBytes) {
        nvs_close(nvs);
        return;
    }
    std::vector<uint8_t> bytes(size);
    result = nvs_get_blob(nvs, kKoreanKey, bytes.data(), &size);
    nvs_close(nvs);
    if (result != ESP_OK || bytes[0] != 1 || bytes[1] > 1) {
        return;
    }
    const auto model = std::span<const uint8_t>(bytes).subspan(kRecordPrefix, KoreanWakeTemplate::kModelBytes);
    const std::string_view name(reinterpret_cast<const char*>(bytes.data() + minimum), size - minimum);
    if (KoreanWakeTemplate::IsValidName(name) && KoreanWakeTemplate::IsValidModel(model)) {
        custom_model_.SetModel(model);
        custom_name_ = name;
        custom_enabled_ = bytes[1] != 0;
        ESP_LOGI(kTag, "CUSTOM_MODEL_LOADED active=%d word=%s", custom_enabled_, custom_name_.c_str());
    }
}

const char* KoreanWakeWord::Configure(std::string_view name, std::span<const uint8_t> packet, bool custom) {
    std::lock_guard configure(config_mutex_);
    std::vector<uint8_t> record{1, static_cast<uint8_t>(custom)};
    std::string selected_name;
    if (packet.empty()) {
        std::lock_guard lock(mutex_);
        if (custom_name_.empty()) {
            return custom ? "没有已保存的韩语模型。" : nullptr;
        }
        if (custom_enabled_ == custom) {
            return nullptr;
        }
        selected_name = custom_name_;
        const auto model = custom_model_.Model();
        record.insert(record.end(), model.begin(), model.end());
    } else {
        if (!KoreanWakeTemplate::IsValidName(name) || !KoreanWakeTemplate::IsValidModel(packet)) {
            return "韩语模型或名称无效。";
        }
        selected_name = name;
        record.insert(record.end(), packet.begin(), packet.end());
    }
    record.insert(record.end(), selected_name.begin(), selected_name.end());
    nvs_handle_t nvs;
    auto result = nvs_open(kWakeNamespace, NVS_READWRITE, &nvs);
    if (result == ESP_OK) {
        result = nvs_set_blob(nvs, kKoreanKey, record.data(), record.size());
        if (result == ESP_OK) {
            result = nvs_commit(nvs);
        }
        nvs_close(nvs);
    }
    if (result != ESP_OK) {
        ESP_LOGW(kTag, "Could not save custom model: %s", esp_err_to_name(result));
        return "无法保存韩语模型。";
    }

    std::lock_guard lock(mutex_);
    custom_model_.SetModel(std::span<const uint8_t>(record).subspan(kRecordPrefix, KoreanWakeTemplate::kModelBytes));
    custom_name_ = std::move(selected_name);
    custom_enabled_ = custom;
    ClearTrialLocked();
    reset_on_feed_ = true;
    ESP_LOGI(kTag, "CUSTOM_MODEL_SAVED active=%d word=%s", custom_enabled_, custom_name_.c_str());
    return nullptr;
}
