#include "wake_word_settings.h"

#include "settings.h"

#include <cctype>

#include <esp_log.h>

namespace {

constexpr char kSettingsNamespace[] = "wake_word";
constexpr char kModeKey[] = "mode";
constexpr char kChineseWakeWord[] = "你好小智";
constexpr char kEnglishWakeWord[] = "hiesp";
const char* TAG = "WakeWordSettings";

enum class WakeWordLanguage {
    kUnknown,
    kChinese,
    kEnglish,
};

WakeWordLanguage ClassifyWakeWord(std::string_view wake_word) {
    if (wake_word.find(kChineseWakeWord) != std::string_view::npos) {
        return WakeWordLanguage::kChinese;
    }

    std::string normalized;
    normalized.reserve(wake_word.size());
    for (unsigned char ch : wake_word) {
        if (ch < 0x80 && std::isalnum(ch)) {
            normalized.push_back(static_cast<char>(std::tolower(ch)));
        }
    }
    if (normalized == kEnglishWakeWord) {
        return WakeWordLanguage::kEnglish;
    }
    return WakeWordLanguage::kUnknown;
}

}  // namespace

WakeWordSettings& WakeWordSettings::GetInstance() {
    static WakeWordSettings instance;
    return instance;
}

WakeWordSettings::WakeWordSettings() {
    Settings settings(kSettingsNamespace, false);
    const int stored = settings.GetInt(kModeKey, static_cast<int>(WakeWordMode::kBoth));
    if (stored >= static_cast<int>(WakeWordMode::kBoth) &&
        stored <= static_cast<int>(WakeWordMode::kEnglish)) {
        mode_.store(static_cast<WakeWordMode>(stored));
    }
    ESP_LOGI(TAG, "Wake word mode: %s", GetModeName());
}

const char* WakeWordSettings::GetModeName() const {
    switch (GetMode()) {
        case WakeWordMode::kChinese:
            return "chinese";
        case WakeWordMode::kEnglish:
            return "english";
        case WakeWordMode::kBoth:
        default:
            return "both";
    }
}

bool WakeWordSettings::SetModeName(std::string_view mode_name) {
    WakeWordMode new_mode;
    if (mode_name == "both") {
        new_mode = WakeWordMode::kBoth;
    } else if (mode_name == "chinese") {
        new_mode = WakeWordMode::kChinese;
    } else if (mode_name == "english") {
        new_mode = WakeWordMode::kEnglish;
    } else {
        return false;
    }

    mode_.store(new_mode);
    Settings settings(kSettingsNamespace, true);
    settings.SetInt(kModeKey, static_cast<int>(new_mode));
    ESP_LOGI(TAG, "Wake word mode changed to: %s", GetModeName());
    return true;
}

bool WakeWordSettings::IsAllowed(std::string_view wake_word) const {
    const WakeWordMode mode = GetMode();
    if (mode == WakeWordMode::kBoth) {
        return true;
    }

    const WakeWordLanguage language = ClassifyWakeWord(wake_word);
    if (language == WakeWordLanguage::kUnknown) {
        // Do not accidentally disable a future or board-specific WakeNet model.
        return true;
    }
    return (mode == WakeWordMode::kChinese && language == WakeWordLanguage::kChinese) ||
           (mode == WakeWordMode::kEnglish && language == WakeWordLanguage::kEnglish);
}

std::vector<std::string> WakeWordSettings::Filter(
    const std::vector<std::string>& wake_words) const {
    std::vector<std::string> enabled;
    enabled.reserve(wake_words.size());
    for (const auto& wake_word : wake_words) {
        if (IsAllowed(wake_word)) {
            enabled.push_back(wake_word);
        }
    }
    return enabled;
}
