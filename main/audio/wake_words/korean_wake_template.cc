#include "korean_wake_template.h"

#include <algorithm>
#include <cmath>

bool KoreanWakeTemplate::IsValidName(std::string_view name) {
    if (name.size() > kMaxNameBytes) {
        return false;
    }
    size_t count = 0;
    size_t first_word = 0;
    for (size_t index = 0; index < name.size();) {
        const auto first = static_cast<uint8_t>(name[index]);
        if (first == ' ' && first_word == 0 && count >= 2) {
            first_word = count;
            ++index;
            continue;
        }
        if (index + 3 > name.size() || (first & 0xf0) != 0xe0) {
            return false;
        }
        const auto second = static_cast<uint8_t>(name[index + 1]);
        const auto third = static_cast<uint8_t>(name[index + 2]);
        const auto codepoint = (first & 0x0f) << 12 | (second & 0x3f) << 6 | (third & 0x3f);
        if ((second & 0xc0) != 0x80 || (third & 0xc0) != 0x80 ||
            codepoint < 0xac00 || codepoint > 0xd7a3) {
            return false;
        }
        ++count;
        index += 3;
    }
    return count <= 8 && count - first_word >= 2;
}

bool KoreanWakeTemplate::IsValidModel(std::span<const uint8_t> packet) {
    return packet.size() == kModelBytes && packet[0] == 'K' && packet[1] == 'W' &&
           packet[2] == 'T' && packet[3] == '2' && packet[4] == kTemplates &&
           packet[5] == kFrames && packet[6] == kBands && packet[7] > 0 && packet[7] <= 40;
}

KoreanWakeTemplate::CalibrationResult KoreanWakeTemplate::MakeCalibratedModel(
    std::span<const Sample, kCalibrationSamples> samples, std::span<uint8_t> packet) {
    if (packet.size() != kModelBytes) {
        return {};
    }
    CalibrationResult result;
    // Each entry measures the pair that excludes the sample at that index.
    result.distances = {Distance(samples[1], samples[2].data()), Distance(samples[0], samples[2].data()),
                        Distance(samples[0], samples[1].data())};
    const auto& [d12, d02, d01] = result.distances;
    const auto distance = std::max({std::min(d02, d01), std::min(d12, d01), std::min(d12, d02)});
    constexpr unsigned kMaxCutoff = 22;
    if (distance + 2 > kMaxCutoff) {
        const auto closest = std::min_element(result.distances.begin(), result.distances.end());
        if (*closest + 2 <= kMaxCutoff) {
            result.sample_to_retry = closest - result.distances.begin();
        }
        return result;
    }
    const uint8_t header[]{'K', 'W', 'T', '2', kTemplates, kFrames, kBands,
                           static_cast<uint8_t>(std::max(12u, distance + 2))};
    std::copy(std::begin(header), std::end(header), packet.begin());
    // Fill the existing model format with the three locally captured templates.
    for (size_t index = 0; index < kTemplates; ++index) {
        const auto& sample = samples[index % samples.size()];
        std::copy(sample.begin(), sample.end(), packet.begin() + sizeof(header) + index * sample.size());
    }
    result.ready = true;
    return result;
}

void KoreanWakeTemplate::SetModel(std::span<const uint8_t> packet) {
    std::copy(packet.begin(), packet.end(), model_.begin());
    Reset();
}

void KoreanWakeTemplate::Clear() {
    model_.fill(0);
    frames_.fill({});
    energy_.fill(0);
    Reset();
}

void KoreanWakeTemplate::Reset() {
    count_ = silence_ = ambient_frames_ = 0;
    noise_floor_ = 30;
    last_distance_ = best_distance_ = 255;
    peak_rms_ = candidates_ = 0;
    active_ = overflow_ = false;
}

KoreanWakeTemplate::TrialMetrics KoreanWakeTemplate::GetTrialMetrics() const {
    return {noise_floor_, peak_rms_, candidates_, best_distance_, model_[7]};
}

KoreanWakeTemplate::Frame KoreanWakeTemplate::Normalize(std::span<const uint16_t, 40> features) {
    std::array<float, kBands> bands;
    float sum = 0;
    for (size_t index = 0; index < bands.size(); ++index) {
        bands[index] = (features[index * 2] + features[index * 2 + 1]) * 0.5f;
        sum += bands[index];
    }
    const auto mean = sum / bands.size();
    float squared = 0;
    for (auto& band : bands) {
        band -= mean;
        squared += band * band;
    }
    const auto scale = std::sqrt(squared / bands.size());
    Frame normalized;
    if (scale <= 1e-6f) {
        normalized.fill(128);
        return normalized;
    }
    for (size_t index = 0; index < bands.size(); ++index) {
        normalized[index] = std::clamp(std::lround(128 + bands[index] * 42 / scale), 0L, 255L);
    }
    return normalized;
}

unsigned KoreanWakeTemplate::Distance(const Sample& sample, const uint8_t* model) {
    constexpr unsigned unreachable = 1u << 30;
    std::array<unsigned, kFrames + 1> previous, current;
    previous.fill(unreachable);
    previous[0] = 0;
    for (int i = 0; i < static_cast<int>(kFrames); ++i) {
        current.fill(unreachable);
        for (int j = std::max(0, i - 4); j < std::min<int>(kFrames, i + 5); ++j) {
            unsigned cost = 0;
            for (size_t band = 0; band < kBands; ++band) {
                cost += std::abs(static_cast<int>(sample[i * kBands + band]) - model[j * kBands + band]);
            }
            current[j + 1] = cost + std::min({previous[j], previous[j + 1], current[j]});
        }
        previous.swap(current);
    }
    constexpr unsigned divisor = kFrames * kBands;
    return (previous.back() + divisor / 2) / divisor;
}

bool KoreanWakeTemplate::FinishSample(Sample& sample, bool recording) const {
    if (overflow_ || count_ < 16) {
        return false;
    }
    const auto peak = *std::max_element(energy_.begin(), energy_.begin() + count_);
    if (recording && (peak < std::max(200u, noise_floor_ * 2) || peak >= 32000)) {
        return false;
    }
    const auto ambient_cutoff = noise_floor_ + std::max(10u, noise_floor_ / 8);
    const auto cutoff = std::max({60u, (static_cast<unsigned>(peak) * 8 + 99) / 100, ambient_cutoff});
    size_t start = 0;
    size_t end = count_ - 1;
    while (start < end && energy_[start] < cutoff) {
        ++start;
    }
    while (end > start && energy_[end] < cutoff) {
        --end;
    }
    start -= std::min<size_t>(2, start);
    end = std::min(count_ - 1, end + 2);
    if (end - start + 1 < 16) {
        return false;
    }

    for (size_t index = 0; index < kFrames; ++index) {
        const auto& frame = frames_[start + (index * (end - start) + (kFrames - 1) / 2) / (kFrames - 1)];
        std::copy(frame.begin(), frame.end(), sample.begin() + index * kBands);
    }
    return true;
}

bool KoreanWakeTemplate::Feed(std::span<const uint16_t, 40> features, unsigned rms) {
    Sample sample;
    if (!Collect(features, rms, sample, false)) {
        return false;
    }
    last_distance_ = 255;
    for (size_t index = 0; index < kTemplates; ++index) {
        last_distance_ = std::min(last_distance_, Distance(sample, model_.data() + 8 + index * sample.size()));
    }
    best_distance_ = std::min(best_distance_, last_distance_);
    ++candidates_;
    return last_distance_ <= model_[7];
}

bool KoreanWakeTemplate::Capture(std::span<const uint16_t, 40> features, unsigned rms, Sample& sample) {
    return Collect(features, rms, sample, true);
}

bool KoreanWakeTemplate::Collect(std::span<const uint16_t, 40> features, unsigned rms, Sample& sample,
                                 bool recording) {
    rms = std::min(rms, 32768u);
    peak_rms_ = std::max(peak_rms_, rms);
    if (ambient_frames_ < kAmbientFrames) {
        energy_[ambient_frames_++] = rms;
        if (ambient_frames_ == kAmbientFrames) {
            // A low percentile keeps a brief tap or an early syllable out of the ambient floor.
            const auto low = energy_.begin() + kAmbientFrames / 4;
            std::nth_element(energy_.begin(), low, energy_.begin() + kAmbientFrames);
            noise_floor_ = std::max(20u, static_cast<unsigned>(*low));
        }
        return false;
    }
    const auto onset = std::max(90u, noise_floor_ + std::max(36u, noise_floor_ * 3 / 4));
    const bool speech = rms >= onset;
    if (!active_ && !speech) {
        noise_floor_ = (noise_floor_ * 15 + std::max(rms, 20u) + 8) / 16;
        if (count_ == 2) {
            frames_[0] = frames_[1];
            energy_[0] = energy_[1];
            --count_;
        }
    }
    active_ = active_ || speech;
    if (count_ < kMaxFrames) {
        frames_[count_] = Normalize(features);
        energy_[count_] = rms;
        ++count_;
    } else {
        overflow_ = true;
    }
    if (!active_) {
        return false;
    }
    silence_ = speech ? 0 : silence_ + 1;
    if (silence_ < kSilenceFrames) {
        return false;
    }
    const auto detected = FinishSample(sample, recording);
    count_ = silence_ = 0;
    active_ = overflow_ = false;
    return detected;
}
