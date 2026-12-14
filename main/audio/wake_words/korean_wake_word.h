#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <span>
#include <string>

#include "korean_wake_template.h"
#include "audio_engine.h"

#include <frontend.h>
#include <tensorflow/lite/micro/micro_interpreter.h>
#include <tensorflow/lite/micro/micro_mutable_op_resolver.h>

class KoreanWakeWord {
public:
    static constexpr char kWord[] = "오픈클로";

    ~KoreanWakeWord();
    bool Initialize();
    void Reset();
    std::string Feed(std::span<const int16_t> pcm);
    std::string CurrentWord() const;
    const char* Configure(std::string_view name, std::span<const uint8_t> packet, bool custom);
    bool StartTrial(std::span<const uint8_t> packet);
    bool StartCapture();
    bool ReadSample(std::span<uint8_t> sample) const;
    void ClearTrial();
    KoreanWakeTrialResult GetTrialResult() const;
    bool TrialActive() const { return trial_active_.load(); }
    bool Ready() const { return ready_.load(); }

private:
    struct HeapFree {
        void operator()(uint8_t* ptr) const;
    };
    std::unique_ptr<uint8_t, HeapFree> arena_;
    std::unique_ptr<uint8_t, HeapFree> variables_;
    FrontendState frontend_{};
    tflite::MicroMutableOpResolver<13> ops_;
    std::unique_ptr<tflite::MicroInterpreter> interpreter_;
    TfLiteTensor* input_ = nullptr;
    TfLiteTensor* output_ = nullptr;
    size_t slice_ = 0;
    size_t consecutive_ = 0;
    uint32_t warmup_ = 0;
    int64_t next_detection_us_ = 0;
    std::atomic<bool> ready_{false};
    mutable std::mutex mutex_;
    std::mutex config_mutex_;
    KoreanWakeTemplate custom_model_;
    std::unique_ptr<KoreanWakeTemplate> trial_model_;
    KoreanWakeTemplate::Sample recorded_sample_{};
    std::atomic<bool> trial_active_{false};
    KoreanWakeTrialResult trial_result_ = KoreanWakeTrialResult::None;
    int64_t trial_deadline_us_ = 0;
    bool trial_recording_ = false;
    std::string custom_name_;
    bool custom_enabled_ = false;
    bool reset_on_feed_ = false;
    uint64_t energy_total_ = 0;
    unsigned energy_samples_ = 0;

    void LoadCustom();
    void ResetLocked();
    void ClearTrialLocked();
    bool BeginTrial(std::span<const uint8_t> packet, bool recording);
};
