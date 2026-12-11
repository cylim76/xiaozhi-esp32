#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>

#include <driver/i2s_std.h>
#include <esp_check.h>
#include <esp_log.h>
#include <esp_timer.h>

#include "../../../main/boards/bread-compact-wifi-lcd/config.h"
#include "korean_wake_word.h"

namespace {
constexpr char kTag[] = "KoreanWakeTest";
constexpr uint32_t kSampleRate = AUDIO_INPUT_SAMPLE_RATE;
constexpr size_t kFramesPerRead = kSampleRate / 100;
constexpr int64_t kReportPeriodUs = 2'000'000;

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
    static KoreanWakeWord detector;
    if (!detector.Initialize()) {
        return;
    }

    i2s_chan_handle_t input = nullptr;
    ESP_ERROR_CHECK(StartMicrophone(input));
    ESP_LOGI(kTag, "MIC_READY WS=%d BCLK=%d DIN=%d sample_rate=%lu",
             AUDIO_I2S_MIC_GPIO_WS, AUDIO_I2S_MIC_GPIO_SCK, AUDIO_I2S_MIC_GPIO_DIN,
             static_cast<unsigned long>(kSampleRate));
    ESP_LOGI(kTag, "LISTENING word=%s (offline)", KoreanWakeWord::kWord);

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
        if (detector.Feed({pcm.data(), count})) {
            const auto metrics = detector.GetMetrics();
            ESP_LOGI(kTag, "WAKE word=%s hits=%lu score=%u/255", KoreanWakeWord::kWord,
                     static_cast<unsigned long>(metrics.detections), static_cast<unsigned>(metrics.last_score));
        }
        if (!detector.Ready()) {
            return;
        }
        const auto now = esp_timer_get_time();
        if (now >= next_report && total_samples > 0) {
            const auto metrics = detector.GetMetrics();
            ESP_LOGI(kTag, "MIC samples=%lu peak=%d rms=%.1f inferences=%lu max_score=%u/255 max_us=%lld hits=%lu",
                     static_cast<unsigned long>(total_samples), peak,
                     std::sqrt(static_cast<double>(energy) / total_samples),
                     static_cast<unsigned long>(metrics.inferences), static_cast<unsigned>(metrics.max_score),
                     static_cast<long long>(metrics.max_inference_us),
                     static_cast<unsigned long>(metrics.detections));
            detector.ClearWindowMetrics();
            next_report = now + kReportPeriodUs;
            total_samples = 0;
            energy = 0;
            peak = 0;
        }
    }
}
