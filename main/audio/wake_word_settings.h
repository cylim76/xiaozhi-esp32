#ifndef WAKE_WORD_SETTINGS_H
#define WAKE_WORD_SETTINGS_H

#include <atomic>
#include <string>
#include <string_view>
#include <vector>

enum class WakeWordMode : int {
    kBoth = 0,
    kChinese = 1,
    kEnglish = 2,
};

class WakeWordSettings {
public:
    static WakeWordSettings& GetInstance();

    WakeWordMode GetMode() const { return mode_.load(); }
    const char* GetModeName() const;
    bool SetModeName(std::string_view mode_name);
    bool IsAllowed(std::string_view wake_word) const;
    std::vector<std::string> Filter(const std::vector<std::string>& wake_words) const;

private:
    WakeWordSettings();

    std::atomic<WakeWordMode> mode_{WakeWordMode::kBoth};
};

#endif  // WAKE_WORD_SETTINGS_H
