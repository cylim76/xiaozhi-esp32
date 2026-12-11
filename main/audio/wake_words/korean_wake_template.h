#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>

class KoreanWakeTemplate {
public:
    static constexpr size_t kModelBytes = 2888;
    static constexpr size_t kMaxNameBytes = 25;

    static bool IsValidName(std::string_view name);
    static bool IsValidModel(std::span<const uint8_t> packet);
    void SetModel(std::span<const uint8_t> packet);
    std::span<const uint8_t> Model() const { return model_; }
    void Reset();
    bool Feed(std::span<const uint16_t, 40> features, unsigned rms);
    unsigned LastDistance() const { return last_distance_; }

private:
    static constexpr size_t kBands = 20;
    static constexpr size_t kFrames = 24;
    static constexpr size_t kTemplates = 6;
    static constexpr size_t kMaxFrames = 200;
    static constexpr size_t kSilenceFrames = 14;
    using Frame = std::array<uint8_t, kBands>;

    static Frame Normalize(std::span<const uint16_t, 40> features);
    static unsigned Distance(const std::array<Frame, kFrames>& sample, const uint8_t* model);
    bool Match();

    std::array<uint8_t, kModelBytes> model_{};
    std::array<Frame, kMaxFrames> frames_{};
    std::array<uint16_t, kMaxFrames> energy_{};
    size_t count_ = 0;
    size_t silence_ = 0;
    unsigned noise_floor_ = 30;
    unsigned last_distance_ = 255;
    bool active_ = false;
    bool overflow_ = false;
};
