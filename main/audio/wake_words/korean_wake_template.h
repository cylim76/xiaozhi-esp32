#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>

class KoreanWakeTemplate {
    static constexpr size_t kBands = 20;
    static constexpr size_t kFrames = 24;

public:
    static constexpr size_t kModelBytes = 2888;
    static constexpr size_t kMaxNameBytes = 25;
    static constexpr size_t kCalibrationSamples = 3;
    using Sample = std::array<uint8_t, kFrames * kBands>;

    struct CalibrationResult {
        bool ready = false;
        size_t sample_to_retry = kCalibrationSamples;
        std::array<unsigned, 3> distances{};
    };

    struct TrialMetrics {
        unsigned background_rms = 0;
        unsigned peak_rms = 0;
        unsigned candidates = 0;
        unsigned best_distance = 255;
        unsigned cutoff = 0;
    };

    static bool IsValidName(std::string_view name);
    static bool IsValidModel(std::span<const uint8_t> packet);
    static CalibrationResult MakeCalibratedModel(std::span<const Sample, kCalibrationSamples> samples,
                                                  std::span<uint8_t> packet);
    void SetModel(std::span<const uint8_t> packet);
    void Clear();
    std::span<const uint8_t> Model() const { return model_; }
    void Reset();
    bool Feed(std::span<const uint16_t, 40> features, unsigned rms);
    bool Capture(std::span<const uint16_t, 40> features, unsigned rms, Sample& sample);
    unsigned LastDistance() const { return last_distance_; }
    TrialMetrics GetTrialMetrics() const;

private:
    static constexpr size_t kTemplates = 6;
    static constexpr size_t kMaxFrames = 200;
    static constexpr size_t kAmbientFrames = 20;
    // Keep short pauses between syllables inside the same candidate utterance.
    static constexpr size_t kSilenceFrames = 22;
    using Frame = std::array<uint8_t, kBands>;

    static Frame Normalize(std::span<const uint16_t, 40> features);
    static unsigned Distance(const Sample& sample, const uint8_t* model);
    bool Collect(std::span<const uint16_t, 40> features, unsigned rms, Sample& sample, bool recording);
    bool FinishSample(Sample& sample, bool recording) const;

    std::array<uint8_t, kModelBytes> model_{};
    std::array<Frame, kMaxFrames> frames_{};
    std::array<uint16_t, kMaxFrames> energy_{};
    size_t count_ = 0;
    size_t ambient_frames_ = 0;
    size_t silence_ = 0;
    unsigned noise_floor_ = 30;
    unsigned last_distance_ = 255;
    unsigned best_distance_ = 255;
    unsigned peak_rms_ = 0;
    unsigned candidates_ = 0;
    bool active_ = false;
    bool overflow_ = false;
};
