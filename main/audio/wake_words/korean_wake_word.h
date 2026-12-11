#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>

#include <frontend.h>
#include <tensorflow/lite/micro/micro_interpreter.h>
#include <tensorflow/lite/micro/micro_mutable_op_resolver.h>

class KoreanWakeWord {
public:
    static constexpr char kWord[] = "오픈클로";

    struct Metrics {
        uint32_t inferences = 0;
        uint32_t detections = 0;
        int64_t max_inference_us = 0;
        uint8_t max_score = 0;
        uint8_t last_score = 0;
    };

    ~KoreanWakeWord();
    bool Initialize();
    void Reset();
    bool Feed(std::span<const int16_t> pcm);
    bool Ready() const { return ready_.load(); }
    Metrics GetMetrics() const { return metrics_; }
    void ClearWindowMetrics();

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
    Metrics metrics_;
    size_t slice_ = 0;
    size_t consecutive_ = 0;
    uint32_t warmup_ = 0;
    int64_t next_detection_us_ = 0;
    std::atomic<bool> ready_{false};
};
