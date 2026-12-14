#ifndef AUDIO_ENGINE_H
#define AUDIO_ENGINE_H

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include <model_path.h>

#include "audio_codec.h"

enum class WakeSetupAction { Status, Start, Listen, Save, Cancel, Default, Custom, SetLanguage };
enum class WakeLanguageMode { Chinese, Korean, Bilingual };
enum class KoreanWakeTrialResult { None, Listening, Matched, Recorded, NoSpeech, TimedOut };

struct WakeSetupStatus {
    bool available = false;
    bool listening = false;
    bool custom_enabled = false;
    bool korean_available = false;
    WakeLanguageMode language_mode = WakeLanguageMode::Chinese;
    uint32_t trial = 0;
    std::array<int, 3> results{};  // 0 pending, 1 detected, -1 timed out
    std::string saved_word;
    std::string saved_pinyin;
    std::string korean_word;
    const char* error = nullptr;
};

class AudioEngine {
public:
    virtual ~AudioEngine() = default;

    virtual bool Initialize(AudioCodec* codec, int frame_duration_ms, srmodel_list_t* models_list) = 0;
    virtual void Feed(std::vector<int16_t>&& data) = 0;

    virtual void EnableWakeWordDetection(bool enable) = 0;
    virtual void EnableVoiceProcessing(bool enable) = 0;
    virtual void EnableDeviceAec(bool enable) = 0;

    virtual bool HasWakeWord() const = 0;
    virtual bool IsWakeWordDetectionEnabled() const = 0;
    virtual bool IsVoiceProcessingEnabled() const = 0;
    virtual bool IsAfeWakeWord() const = 0;
    virtual std::vector<std::string> GetWakeWords() const = 0;
    virtual size_t GetFeedSize() const = 0;

    virtual void OnWakeWordDetected(std::function<void(const std::string& wake_word)> callback) = 0;
    virtual void OnOutput(std::function<void(std::vector<int16_t>&& data)> callback) = 0;
    virtual void OnVadStateChange(std::function<void(bool speaking)> callback) = 0;

    virtual bool UsesWebWakeProfiles() const { return false; }
    virtual WakeSetupStatus ConfigureWakeWord(WakeSetupAction, uint32_t, const std::string&,
                                              const std::string&) {
        return {};
    }
    virtual const char* ConfigureKoreanWake(std::string_view, std::span<const uint8_t>, bool) {
        return "当前固件没有韩语模型。";
    }
    virtual bool StartKoreanWakeTrial(std::span<const uint8_t>) { return false; }
    virtual bool StartKoreanWakeCapture() { return false; }
    virtual bool ReadKoreanWakeSample(std::span<uint8_t>) const { return false; }
    virtual void ClearKoreanWakeTrial() {}
    virtual KoreanWakeTrialResult GetKoreanWakeTrialResult() const { return KoreanWakeTrialResult::None; }

    virtual void EncodeWakeWordData() = 0;
    virtual bool GetWakeWordOpus(std::vector<uint8_t>& opus) = 0;
    virtual const std::string& GetLastDetectedWakeWord() const = 0;
};

#endif
