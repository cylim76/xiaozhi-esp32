#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <new>

#include <driver/i2s_std.h>
#include <esp_check.h>
#include <esp_err.h>
#include <esp_heap_caps.h>
#include <esp_log.h>
#include <esp_timer.h>
#include <frontend.h>
#include <frontend_util.h>
#include <tensorflow/lite/micro/micro_interpreter.h>
#include <tensorflow/lite/micro/micro_mutable_op_resolver.h>
#include <tensorflow/lite/micro/micro_resource_variable.h>
#include <tensorflow/lite/micro/schema/schema_generated.h>

#include "../../../main/boards/bread-compact-wifi-lcd/config.h"

// Model, input features and detection settings follow AgentDeck's MIT-licensed
// OpenClaw implementation. See models/LICENSE-AgentDeck.txt for attribution.
extern const uint8_t model_start[] asm("_binary_openclaw_wake_word_tflite_start");

namespace {
constexpr char kTag[] = "KoreanWake";
constexpr uint32_t kSampleRate = AUDIO_INPUT_SAMPLE_RATE;
constexpr size_t kFramesPerRead = kSampleRate / 100;
constexpr size_t kFeatureChannels = 40;
constexpr size_t kFeatureSlices = 2;
constexpr size_t kArenaBytes = 256 * 1024;
constexpr size_t kVariableBytes = 32 * 1024;
constexpr uint8_t kScoreCutoff = 128;
constexpr size_t kConsecutiveScores = 5;
constexpr uint32_t kWarmupInferences = 50;
constexpr int64_t kDetectionCooldownUs = 1'000'000;
constexpr int64_t kReportPeriodUs = 2'000'000;

class WakeDetector {
public:
    bool Initialize() {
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
        auto* arena = static_cast<uint8_t*>(heap_caps_aligned_alloc(16, kArenaBytes, caps));
        auto* variable_arena = static_cast<uint8_t*>(heap_caps_aligned_alloc(16, kVariableBytes, caps));
        if (!arena || !variable_arena) {
            ESP_LOGE(kTag, "Could not allocate the model arenas in PSRAM");
            return false;
        }
        auto* allocator = tflite::MicroAllocator::Create(variable_arena, kVariableBytes);
        auto* variables = allocator ? tflite::MicroResourceVariables::Create(allocator, 20) : nullptr;
        if (!variables) {
            ESP_LOGE(kTag, "Could not initialize model state");
            return false;
        }
        interpreter_ = new (interpreter_storage_) tflite::MicroInterpreter(
            model, ops_, arena, kArenaBytes, variables);
        if (interpreter_->AllocateTensors() != kTfLiteOk) {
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
            FrontendFreeStateContents(&frontend_);
            return false;
        }
        FrontendReset(&frontend_);
        ESP_LOGI(kTag, "MODEL_READY word=오픈클로 arena=%u cutoff=%u consecutive=%u",
                 static_cast<unsigned>(interpreter_->arena_used_bytes()),
                 static_cast<unsigned>(kScoreCutoff), static_cast<unsigned>(kConsecutiveScores));
        return true;
    }

    bool Process(const int16_t* samples, size_t count) {
        while (count > 0) {
            size_t consumed = 0;
            const auto features = FrontendProcessSamples(&frontend_, samples, count, &consumed);
            if (consumed == 0) break;
            samples += consumed;
            count -= consumed;
            if (features.size != kFeatureChannels) continue;

            const float scale = 25.6f * input_->params.scale;
            for (size_t channel = 0; channel < kFeatureChannels; ++channel) {
                const auto value = std::lround(features.values[channel] / scale) + input_->params.zero_point;
                input_->data.int8[slice_ * kFeatureChannels + channel] =
                    static_cast<int8_t>(std::clamp(value, -128L, 127L));
            }
            if (++slice_ < kFeatureSlices) continue;
            slice_ = 0;

            const auto start = esp_timer_get_time();
            if (interpreter_->Invoke() != kTfLiteOk) {
                ESP_LOGE(kTag, "Model inference failed");
                return false;
            }
            const auto now = esp_timer_get_time();
            max_inference_us_ = std::max(max_inference_us_, now - start);
            const auto score = output_->data.uint8[0];
            max_score_ = std::max(max_score_, score);
            ++inferences_;
            if (inferences_ == kWarmupInferences) {
                ESP_LOGI(kTag, "LISTENING word=오픈클로 (offline)");
            }
            const bool above_cutoff = score >= kScoreCutoff && inferences_ > kWarmupInferences;
            consecutive_ = above_cutoff ? consecutive_ + 1 : 0;
            if (consecutive_ >= kConsecutiveScores && now >= next_detection_us_) {
                ++detections_;
                ESP_LOGI(kTag, "WAKE word=오픈클로 hits=%lu score=%u/255",
                         static_cast<unsigned long>(detections_), static_cast<unsigned>(score));
                next_detection_us_ = now + kDetectionCooldownUs;
                consecutive_ = 0;
            }
        }
        return true;
    }

    void Report(uint32_t samples, int peak, double rms) {
        ESP_LOGI(kTag, "MIC samples=%lu peak=%d rms=%.1f inferences=%lu max_score=%u/255 max_us=%lld hits=%lu",
                 static_cast<unsigned long>(samples), peak, rms, static_cast<unsigned long>(inferences_),
                 static_cast<unsigned>(max_score_), static_cast<long long>(max_inference_us_),
                 static_cast<unsigned long>(detections_));
        max_score_ = 0;
        max_inference_us_ = 0;
    }

private:
    FrontendState frontend_{};
    tflite::MicroMutableOpResolver<13> ops_;
    alignas(tflite::MicroInterpreter) uint8_t interpreter_storage_[sizeof(tflite::MicroInterpreter)]{};
    tflite::MicroInterpreter* interpreter_ = nullptr;
    TfLiteTensor* input_ = nullptr;
    TfLiteTensor* output_ = nullptr;
    size_t slice_ = 0;
    size_t consecutive_ = 0;
    uint32_t inferences_ = 0;
    uint32_t detections_ = 0;
    int64_t max_inference_us_ = 0;
    int64_t next_detection_us_ = 0;
    uint8_t max_score_ = 0;
};

esp_err_t StartMicrophone(i2s_chan_handle_t& input) {
    i2s_chan_config_t channel = I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_1, I2S_ROLE_MASTER);
    channel.dma_desc_num = 8;
    channel.dma_frame_num = kFramesPerRead;
    ESP_RETURN_ON_ERROR(i2s_new_channel(&channel, nullptr, &input), kTag, "I2S channel");

    i2s_std_config_t config{};
    config.clk_cfg = I2S_STD_CLK_DEFAULT_CONFIG(kSampleRate);
    config.slot_cfg = I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_32BIT, I2S_SLOT_MODE_MONO);
    config.slot_cfg.slot_mask = I2S_STD_SLOT_LEFT;
    config.gpio_cfg.mclk = I2S_GPIO_UNUSED;
    config.gpio_cfg.bclk = AUDIO_I2S_MIC_GPIO_SCK;
    config.gpio_cfg.ws = AUDIO_I2S_MIC_GPIO_WS;
    config.gpio_cfg.dout = I2S_GPIO_UNUSED;
    config.gpio_cfg.din = AUDIO_I2S_MIC_GPIO_DIN;
    ESP_RETURN_ON_ERROR(i2s_channel_init_std_mode(input, &config), kTag, "I2S microphone");
    return i2s_channel_enable(input);
}
}  // namespace

extern "C" void app_main() {
    static WakeDetector detector;
    if (!detector.Initialize()) return;

    i2s_chan_handle_t input = nullptr;
    ESP_ERROR_CHECK(StartMicrophone(input));
    ESP_LOGI(kTag, "MIC_READY WS=%d BCLK=%d DIN=%d sample_rate=%lu",
             AUDIO_I2S_MIC_GPIO_WS, AUDIO_I2S_MIC_GPIO_SCK, AUDIO_I2S_MIC_GPIO_DIN,
             static_cast<unsigned long>(kSampleRate));

    std::array<int32_t, kFramesPerRead> raw{};
    std::array<int16_t, kFramesPerRead> pcm{};
    int64_t next_report = esp_timer_get_time() + kReportPeriodUs;
    int64_t energy = 0;
    uint32_t total_samples = 0;
    int peak = 0;
    while (true) {
        size_t bytes = 0;
        const auto result = i2s_channel_read(input, raw.data(), sizeof(raw), &bytes, 1000);
        if (result != ESP_OK) {
            ESP_LOGW(kTag, "I2S read: %s", esp_err_to_name(result));
            continue;
        }
        const size_t count = bytes / sizeof(raw[0]);
        for (size_t i = 0; i < count; ++i) {
            const int sample = std::clamp(static_cast<int>(raw[i] >> 12), -32768, 32767);
            pcm[i] = static_cast<int16_t>(sample);
            peak = std::max(peak, std::abs(sample));
            energy += static_cast<int64_t>(sample) * sample;
        }
        total_samples += count;
        if (!detector.Process(pcm.data(), count)) return;
        const auto now = esp_timer_get_time();
        if (now >= next_report && total_samples > 0) {
            detector.Report(total_samples, peak, std::sqrt(static_cast<double>(energy) / total_samples));
            next_report = now + kReportPeriodUs;
            total_samples = 0;
            energy = 0;
            peak = 0;
        }
    }
}
