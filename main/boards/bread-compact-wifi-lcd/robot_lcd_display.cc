#include "robot_lcd_display.h"

#include "application.h"
#include "audio_codec.h"
#include "backlight.h"
#include "board.h"
#include "lvgl_theme.h"
#include "settings.h"
#include "text_chat_server.h"

#include <esp_timer.h>
#include <wifi_manager.h>

#include <algorithm>
#include <ctime>

void RobotLcdDisplay::SetupUI() {
    if (setup_ui_called_)
        return;
    SpiLcdDisplay::SetupUI();
#if CONFIG_USE_DEFAULT_MESSAGE_STYLE && CONFIG_LCD_ST7789_240X320
    if (!display_)
        return;
    DisplayLockGuard guard(this);
    if (!guard)
        return;
    // Reuse the standard clock, status, notification and provisioning layers.
    lv_obj_add_flag(emoji_box_, LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_flag(bottom_bar_, LV_OBJ_FLAG_HIDDEN);
    const auto* icons = static_cast<LvglTheme*>(current_theme_)->large_icon_font()->font();
    panel_.Create(lv_screen_active(), icons, [](PanelAction action) {
        Application::GetInstance().Schedule(
            [action]() { TextChatServer::GetInstance().HandleControl(action); });
    });
    controls_.automatic = Settings("display").GetBool("night_auto");
    controls_.brightness = std::clamp<int>(Settings("display").GetInt("brightness", 75), 10, 100);
    settle_until_ = esp_timer_get_time() + 750000;
    LayoutPanel();
    InitTouch();
#endif
}

void RobotLcdDisplay::LayoutPanel() {
    const int w = lv_display_get_horizontal_resolution(display_);
    const int h = lv_display_get_vertical_resolution(display_);
    controls_.night = current_theme_->name() == "dark";
    auto color = lv_color_hex(controls_.night ? 0x91f6a6 : 0x173c40);
    auto bg = lv_color_hex(controls_.night ? 0x000000 : 0xf9faf4);
    auto* screen = lv_screen_active();
    for (auto* obj : {screen, container_, top_bar_})
        lv_obj_set_style_bg_color(obj, bg, 0);
    for (auto* obj :
         {screen, network_label_, mute_label_, battery_label_, status_label_, notification_label_})
        lv_obj_set_style_text_color(obj, color, 0);
    lv_obj_set_width(top_bar_, w - 44);
    lv_obj_set_height(top_bar_, 42);
    lv_obj_align(top_bar_, LV_ALIGN_TOP_LEFT, 0, 0);
    lv_obj_set_size(status_bar_, w - 44, 42);
    lv_obj_align(status_bar_, LV_ALIGN_TOP_LEFT, 0, 0);
    for (auto* label : {status_label_, notification_label_}) {
        lv_obj_set_width(label, w - 140);
        lv_label_set_long_mode(label, LV_LABEL_LONG_SCROLL_CIRCULAR);
    }
    panel_.Sync(controls_);
    panel_.Layout(w, h);
}

void RobotLcdDisplay::SetTheme(Theme* theme) {
    if (!theme)
        return;
    DisplayLockGuard guard(this);
    if (!guard)
        return;
    SpiLcdDisplay::SetTheme(theme);
    if (HasPanel())
        LayoutPanel();
}

void RobotLcdDisplay::SetNight(bool night) {
    if (controls_.night != night)
        SetTheme(LvglThemeManager::GetInstance().GetTheme(night ? "dark" : "light"));
}

void RobotLcdDisplay::SetPreviewImage(std::unique_ptr<LvglImage> image) {
    if (!HasPanel())
        return SpiLcdDisplay::SetPreviewImage(std::move(image));
    DisplayLockGuard guard(this);
    if (!guard)
        return;
    panel_.ShowPreview(image != nullptr);
    SpiLcdDisplay::SetPreviewImage(std::move(image));
    lv_obj_add_flag(emoji_box_, LV_OBJ_FLAG_HIDDEN);
}

void RobotLcdDisplay::SetAutomatic(bool enabled) {
    if (controls_.automatic == enabled)
        return;
    Settings("display", true).SetBool("night_auto", enabled);
    controls_.automatic = enabled;
}

void RobotLcdDisplay::SetChatMessage(const char* role, const char* content) {
    if (!HasPanel())
        return SpiLcdDisplay::SetChatMessage(role, content);
    DisplayLockGuard guard(this);
    if (guard)
        panel_.Message(content);
}
void RobotLcdDisplay::RemoveChatMessage(const char* role, const char* content) {
    if (!HasPanel())
        return SpiLcdDisplay::RemoveChatMessage(role, content);
    DisplayLockGuard guard(this);
    if (guard)
        panel_.Remove(content);
}
void RobotLcdDisplay::ClearChatMessages() {
    if (!HasPanel())
        return SpiLcdDisplay::ClearChatMessages();
    SetChatMessage("system", "");
}
void RobotLcdDisplay::SetHideSubtitle(bool hide) {
    if (!HasPanel())
        return SpiLcdDisplay::SetHideSubtitle(hide);
    DisplayLockGuard guard(this);
    if (guard)
        panel_.HideSubtitles(hide);
}
bool RobotLcdDisplay::SetEmotion(const char* emotion) {
    if (!HasPanel())
        return SpiLcdDisplay::SetEmotion(emotion);
    DisplayLockGuard guard(this);
    if (guard)
        panel_.Emotion(emotion);
    return static_cast<bool>(guard);
}

void RobotLcdDisplay::UpdateStatusBar(bool update_all) {
    SpiLcdDisplay::UpdateStatusBar(update_all);
    if (HasPanel()) {
        Application::GetInstance().Schedule(
            [] { TextChatServer::GetInstance().RefreshControls(); });
    }
}

void RobotLcdDisplay::ShowWifiProvisioning(const std::string& ssid, const std::string& url) {
    if (HasPanel()) {
        if (controls_.asleep)
            SetSleep(false);
        controls_.network = false;
        DisplayLockGuard guard(this);
        if (guard) {
            panel_.CloseDrawer();
            panel_.Sync(controls_);
        }
    }
    SpiLcdDisplay::ShowWifiProvisioning(ssid, url);
}

void RobotLcdDisplay::SetSleep(bool sleep) {
    controls_.asleep = sleep;
    controls_.network = false;
    if (auto* light = Board::GetInstance().GetBacklight()) {
        int target = sleep ? 0 : controls_.brightness;
        // SetBrightness ignores a request equal to the instantaneous PWM value,
        // even if a fade in the opposite direction is still pending.
        check_fade_ = light->brightness() == target && esp_timer_get_time() < settle_until_;
        light->SetBrightness(target);
    }
    settle_until_ = esp_timer_get_time() + 750000;
}

void RobotLcdDisplay::RefreshControls() {
    if (!HasPanel())
        return;
    auto& app = Application::GetInstance();
    auto& board = Board::GetInstance();
    auto& wifi = WifiManager::GetInstance();
    auto& c = controls_;
    const auto device = app.GetDeviceState();
    c.listening = device == kDeviceStateListening;
    c.speaking = device == kDeviceStateSpeaking || device == kDeviceStateNotifying;
    c.idle = device == kDeviceStateIdle;
    c.muted_mic = app.IsMicrophoneStandby();
    if (auto* codec = board.GetAudioCodec())
        c.volume = codec->output_volume();
    const auto now = esp_timer_get_time();
    if (c.network && now >= network_until_)
        c.network = false;
    if (auto* light = board.GetBacklight(); light && now >= settle_until_) {
        // Observe brightness changes made through the voice tool after its fade settles.
        int value = light->brightness();
        if (check_fade_) {
            check_fade_ = false;
            SetSleep(c.asleep);
        } else {
            if (value)
                c.brightness = value;
            c.asleep = !value;
        }
    }
    const time_t seconds = time(nullptr);
    struct tm local{};
    c.clock_valid = localtime_r(&seconds, &local) && local.tm_year >= 125;
    if (c.automatic && c.clock_valid)
        SetNight(local.tm_hour >= 22 || local.tm_hour < 7);
    const bool online = wifi.IsConnected() && !wifi.IsConfigMode();
    c.ip = online ? wifi.GetIpAddress() : "";
    c.ssid = online ? wifi.GetSsid() : "";
    if (c.ip == "0.0.0.0")
        c.ip.clear();
    DisplayLockGuard guard(this);
    if (!guard)
        return;
    panel_.Tick();
    c.page = panel_.page();
    c.pages = panel_.pages();
    panel_.Sync(c);
}

const char* RobotLcdDisplay::ApplyControl(PanelAction action, int value) {
    using A = PanelAction;
    if (!HasPanel())
        return "当前屏幕不支持快捷控制";
    auto& c = controls_;
    auto* backlight = Board::GetInstance().GetBacklight();
    switch (action) {
        case A::Night:
            SetAutomatic(false);
            SetNight(value < 0 ? !c.night : value == 1);
            break;
        case A::AutoNight:
            SetAutomatic(value == 1);
            break;
        case A::Sleep:
        case A::Wake:
            SetSleep(action == A::Sleep);
            break;
        case A::Network:
            if (c.asleep)
                SetSleep(false);
            c.network = value < 0 ? !c.network : value == 1;
            network_until_ = esp_timer_get_time() + 60000000;
            break;
        case A::Dim:
        case A::Brighten:
        case A::Brightness: {
            if (!backlight)
                return "没有可用的背光";
            int target =
                action == A::Brightness ? value : c.brightness + (action == A::Dim ? -5 : 5);
            c.brightness = std::clamp(target, 10, 100);
            Settings("display", true).SetInt("brightness", c.brightness);
            SetSleep(false);
            break;
        }
        case A::Previous:
        case A::Next: {
            DisplayLockGuard guard(this);
            if (!guard || !panel_.TurnPage(action == A::Previous ? -1 : 1))
                return "没有更多字幕";
            break;
        }
        default:
            return "未知操作";
    }
    return nullptr;
}
