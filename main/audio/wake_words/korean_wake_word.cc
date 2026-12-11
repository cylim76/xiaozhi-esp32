#include "korean_wake_word.h"

#include <algorithm>
#include <cmath>
#include <new>

#include <esp_heap_caps.h>
#include <esp_log.h>
#include <esp_timer.h>
#include <frontend_util.h>
#include <tensorflow/lite/micro/micro_resource_variable.h>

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
    ready_ = true;
    ESP_LOGI(kTag, "MODEL_READY word=%s arena=%u cutoff=%u", kWord,
             static_cast<unsigned>(interpreter_->arena_used_bytes()),
             static_cast<unsigned>(kScoreCutoff));
    return true;
}

void KoreanWakeWord::Reset() {
    if (!ready_) {
        return;
    }
    slice_ = consecutive_ = warmup_ = 0;
    next_detection_us_ = 0;
    FrontendReset(&frontend_);
    ready_ = interpreter_->Reset() == kTfLiteOk;
    if (!ready_) {
        ESP_LOGE(kTag, "Could not reset the model");
    }
}

bool KoreanWakeWord::Feed(std::span<const int16_t> pcm) {
    if (!ready_) {
        return false;
    }
    while (!pcm.empty()) {
        size_t consumed = 0;
        const auto features = FrontendProcessSamples(&frontend_, pcm.data(), pcm.size(), &consumed);
        if (consumed == 0) {
            break;
        }
        pcm = pcm.subspan(consumed);
        if (features.size != kFeatureChannels) {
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

        const auto start = esp_timer_get_time();
        if (interpreter_->Invoke() != kTfLiteOk) {
            ESP_LOGE(kTag, "Model inference failed");
            ready_ = false;
            return false;
        }
        const auto now = esp_timer_get_time();
        const auto score = output_->data.uint8[0];
        metrics_.max_inference_us = std::max(metrics_.max_inference_us, now - start);
        metrics_.max_score = std::max(metrics_.max_score, score);
        metrics_.last_score = score;
        ++metrics_.inferences;
        if (warmup_ < kWarmupInferences) {
            ++warmup_;
            continue;
        }
        consecutive_ = score >= kScoreCutoff ? consecutive_ + 1 : 0;
        if (consecutive_ >= kConsecutiveScores && now >= next_detection_us_) {
            ++metrics_.detections;
            next_detection_us_ = now + kDetectionCooldownUs;
            consecutive_ = 0;
            return true;
        }
    }
    return false;
}

void KoreanWakeWord::ClearWindowMetrics() {
    metrics_.max_score = 0;
    metrics_.max_inference_us = 0;
}
