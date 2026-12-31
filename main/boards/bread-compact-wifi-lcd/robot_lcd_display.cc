#include "robot_lcd_display.h"

#include "application.h"
#include "assets/lang_config.h"
#include "audio_codec.h"
#include "backlight.h"
#include "board.h"
#include "lvgl_theme.h"
#include "office_inventory.h"
#include "office_usb.h"
#include "robot_clock_service.h"
#include "robot_schedule.h"
#include "robot_weather.h"
#include "settings.h"
#include "text_chat_server.h"

#include <esp_timer.h>
#include <wifi_manager.h>

#include <algorithm>
#include <cstdio>
#include <cstring>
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
#if CONFIG_ROBOT_OFFICE_USB
    constexpr bool office_supported = true;
#else
    constexpr bool office_supported = false;
#endif
    panel_.Create(
        lv_screen_active(), icons,
        [](PanelAction action) {
            Application::GetInstance().Schedule(
                [action]() { TextChatServer::GetInstance().HandleControl(action); });
        },
        office_supported);
    controls_.automatic = Settings("display").GetBool("night_auto", true);
    if (controls_.automatic)
        hold_until_ = Settings("display").GetInt("night_hold", 0);
    controls_.override_active = hold_until_ != 0;
    controls_.brightness = std::clamp<int>(Settings("display").GetInt("brightness", 75), 10, 100);
    settle_until_ = esp_timer_get_time() + 750000;
    LayoutPanel();
    InitTouch();
    mirror_.Attach(
        display_,
        [](void* context) {
            auto& lcd = *static_cast<RobotLcdDisplay*>(context);
            using View = RobotMirror::View;
            const auto state = Application::GetInstance().GetDeviceState();
            if (lcd.panel_.code_visible() || lcd.private_inventory_visible_ ||
                lcd.wifi_provisioning_panel_ || state == kDeviceStateWifiConfiguring ||
                state == kDeviceStateActivating ||
                (!lv_obj_has_flag(lcd.notification_label_, LV_OBJ_FLAG_HIDDEN) &&
                 (std::strncmp(lv_label_get_text(lcd.notification_label_), "Gateway code:", 13) ==
                      0 ||
                  std::strncmp(lv_label_get_text(lcd.notification_label_), "Office code:", 12) ==
                      0)))
                return View::Private;
            if (lcd.panel_.asleep())
                return View::Sleep;
            if (lcd.panel_.alert_visible() && !lcd.panel_.drawer_open())
                return View::Reminder;
            if (lcd.panel_.network())
                return View::Network;
            return lcd.panel_.drawer_open() ? View::Drawer : View::Main;
        },
        this);
#endif
}

RobotMirror::Result RobotLcdDisplay::ScreenRequest(const uint32_t* request, size_t words,
                                                   RobotMirror::Packet& packet) {
    if (!Lock(30))
        return RobotMirror::Result::Busy;
    using Result = RobotMirror::Result;
    auto result = Result::Stale;
    if (words == 1) {
        result = mirror_.Poll(request[0], packet);
    } else if (words == 3) {
        result = mirror_.Tap(request[0], request[1], request[2]);
    } else if (words == 5 && mirror_.CanTouch(request[0], request[1], request[2]) &&
               mirror_.CanTouch(request[0], request[3], request[4])) {
        // Only the weather strip accepts a swipe. Never convert a drag into a button press.
        panel_.SwipeForecast({int(request[1]), int(request[2])},
                             {int(request[3]), int(request[4])});
        result = Result::Unchanged;
    }
    Unlock();
    return result;
}

bool RobotLcdDisplay::ShowOfficeCode(const std::string& digits, int64_t deadline) {
    DisplayLockGuard guard(this);
    if (!guard || !HasPanel())
        return false;
    const auto remaining = (deadline - esp_timer_get_time()) / 1000;
    if (digits.empty() || remaining <= 0) {
        panel_.ShowCode(nullptr, 0);
    } else {
        panel_.ShowCode(digits.c_str(), remaining);
    }
    return true;
}

void RobotLcdDisplay::ApplyPanelColors(bool force) {
    const auto colors = panel_.palette();
    if (!force && panel_background_ == colors.bg)
        return;
    panel_background_ = colors.bg;
    auto* screen = lv_screen_active();
    for (auto* obj : {screen, container_, top_bar_})
        lv_obj_set_style_bg_color(obj, lv_color_hex(colors.bg), 0);
    for (auto* obj :
         {screen, network_label_, mute_label_, battery_label_, status_label_, notification_label_})
        lv_obj_set_style_text_color(obj, lv_color_hex(colors.text), 0);
}

void RobotLcdDisplay::LayoutPanel() {
    const int w = lv_display_get_horizontal_resolution(display_);
    const int h = lv_display_get_vertical_resolution(display_);
    controls_.night = current_theme_->name() == "dark";
    lv_obj_set_width(top_bar_, w - 44);
    lv_obj_set_height(top_bar_, 42);
    lv_obj_align(top_bar_, LV_ALIGN_TOP_LEFT, 0, 0);
    // Only the icon row reserves the gear. The time is centered on the entire LCD.
    lv_obj_set_size(status_bar_, w, 42);
    lv_obj_align(status_bar_, LV_ALIGN_TOP_MID, 0, 0);
    for (auto* label : {status_label_, notification_label_}) {
        lv_obj_set_width(label, w - 140);
        lv_label_set_long_mode(label, LV_LABEL_LONG_SCROLL_CIRCULAR);
    }
    panel_.Sync(controls_);
    panel_.Layout(w, h);
    ApplyPanelColors(true);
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

bool RobotLcdDisplay::SetUserTheme(Theme* theme) {
    if (!HasPanel())
        return Display::SetUserTheme(theme);
    if (!theme || (theme->name() != "dark" && theme->name() != "light"))
        return false;
    return !ApplyControl(PanelAction::Night, theme->name() == "dark") && GetTheme() == theme;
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

void RobotLcdDisplay::SetHold(int32_t until) {
    if (until == hold_until_)
        return;
    hold_until_ = until;
    controls_.override_active = until != 0;
    Settings("display", true).SetInt("night_hold", until);
}

void RobotLcdDisplay::SetAutomatic(bool enabled) {
    if (controls_.automatic == enabled)
        return;
    SetHold(0);
    Settings("display", true).SetBool("night_auto", enabled);
    controls_.automatic = enabled;
}

void RobotLcdDisplay::SetChatMessage(const char* role, const char* content) {
    if (!HasPanel())
        return SpiLcdDisplay::SetChatMessage(role, content);
    DisplayLockGuard guard(this);
    if (guard) {
        // Keep the local result readable through the agent's spoken acknowledgement.
        const bool result =
            role && std::strcmp(role, "office_inventory") == 0 && content && *content;
        const auto now = esp_timer_get_time();
        if (private_inventory_visible_ && now < inventory_until_ && !result &&
            (!content || !*content || (role && std::strcmp(role, "assistant") == 0)))
            return;
        private_inventory_visible_ = result;
        inventory_until_ = result ? now + 30000000 : 0;
        panel_.Message(content);
        ApplyPanelColors();
    }
}
void RobotLcdDisplay::RemoveChatMessage(const char* role, const char* content) {
    if (!HasPanel())
        return SpiLcdDisplay::RemoveChatMessage(role, content);
    DisplayLockGuard guard(this);
    if (guard) {
        panel_.Remove(content);
        ApplyPanelColors();
    }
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
    if (guard) {
        panel_.HideSubtitles(hide);
        ApplyPanelColors();
    }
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
            ApplyPanelColors();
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
    if (c.automatic && c.clock_valid) {
        int32_t until = hold_until_;
        const bool night = robot_schedule::Resolve(local, seconds, c.night, until);
        SetHold(until);
        SetNight(night);
    }
    const bool online = wifi.IsConnected() && !wifi.IsConfigMode();
    c.ip = online ? wifi.GetIpAddress() : "";
    c.ssid = online ? wifi.GetSsid() : "";
    if (c.ip == "0.0.0.0")
        c.ip.clear();

    ClockFace face;
    if (c.clock_valid) {
        face.hour = local.tm_hour;
        face.minute = local.tm_min;
    }
    RobotWeather::Instance().Update(online && c.clock_valid, c.idle, &face);
    const auto cue =
        robot_clock::Tick(seconds, c.idle && app.GetAudioService().IsPlaybackIdle(), c.volume > 0);
    c.reminder_id = cue.id;
    c.reminder = cue.text;
    std::string hint;
    const bool zh = panel_.chinese_labels();
    char date[48]{};
    const char* badge = "";
    uint32_t tint = 0x91f6a6;
#if CONFIG_ROBOT_OFFICE_USB
    const auto status = office_inventory::ReadStatus();
    c.office = status.enabled;
    if (c.office) {
        if (status.state == "approved")
            badge = zh ? "已连接" : "Online";
        else if (status.state == "usb")
            badge = "USB";
        else if (status.state == "querying")
            badge = zh ? "查询中" : "Query";
        else if (status.state == "pending" || status.state == "connecting") {
            badge = status.state == "pending" ? (zh ? "待批准" : "Pending")
                                              : (zh ? "连接中" : "Linking");
            tint = 0xffc652;
        } else {
            badge = status.state == "revoked" ? (zh ? "已撤销" : "Revoked")
                                              : (zh ? "连接异常" : "Offline");
            tint = 0xff8875;
        }
    }
#endif
    if (c.idle) {
        if (c.clock_valid) {
            static constexpr const char* days[] = {"日", "一", "二", "三", "四", "五", "六"};
            static constexpr const char* weekdays[] = {"Sun", "Mon", "Tue", "Wed",
                                                       "Thu", "Fri", "Sat"};
            std::snprintf(date, sizeof(date), zh ? "%02d/%02d 周%s" : "%02d/%02d %s",
                          local.tm_mon + 1, local.tm_mday,
                          zh ? days[local.tm_wday] : weekdays[local.tm_wday]);
        }
        face.date = date;
        if (hint.empty() && c.muted_mic) {
            hint = "麦克风已静音";
        } else if (hint.empty() && app.GetAudioService().IsWakeWordRunning()) {
            const auto words = app.GetAudioService().GetWakeWords();
            std::string unique;
            for (auto it = words.begin(); it != words.end(); ++it) {
                if (it->empty() || std::find(words.begin(), it, *it) != it)
                    continue;
                if (!unique.empty())
                    unique += " / ";
                unique += *it;
            }
            if (!unique.empty())
                hint = "请说：" + unique;
        }
    }
    DisplayLockGuard guard(this);
    if (!guard)
        return;
    if (private_inventory_visible_ && now >= inventory_until_) {
        private_inventory_visible_ = false;
        panel_.Message("");
    }
    if (c.idle && status_label_) {
        if (std::strcmp(lv_label_get_text(status_label_), badge) != 0)
            lv_label_set_text(status_label_, badge);
        if (c.office && panel_.showing_clock())
            lv_obj_set_style_text_color(status_label_, lv_color_hex(tint), 0);
    } else if (status_label_) {
        lv_obj_set_style_text_color(status_label_, lv_color_hex(panel_.palette().text), 0);
    }
    panel_.Standby(hint, face);
    panel_.Tick();
    c.page = panel_.page();
    c.pages = panel_.pages();
    panel_.Sync(c);
    ApplyPanelColors();
}

const char* RobotLcdDisplay::ApplyControl(PanelAction action, int value) {
    using A = PanelAction;
    if (!HasPanel())
        return "当前屏幕不支持快捷控制";
    auto& c = controls_;
    auto* backlight = Board::GetInstance().GetBacklight();
    switch (action) {
#if CONFIG_ROBOT_OFFICE_USB
        case A::Office: {
            const auto* error = office_inventory::Toggle();
            if (error)
                ShowNotification(error);
            return error;
        }
#endif
        case A::Later:
        case A::Done: {
            if (!c.reminder_id)
                return "没有待处理的提醒";
            const std::string op = action == A::Later ? "later" : "done";
            const auto result = robot_clock::Command(
                "{\"action\":\"" + op + "\",\"id\":" + std::to_string(c.reminder_id) + "}");
            if (result.find("\"ok\":true") == std::string::npos)
                return "处理提醒失败";
            robot_clock::Stop();
            break;
        }
        case A::Night: {
            const bool night = value < 0 ? !c.night : value == 1;
            SetNight(night);
            if (c.night != night)
                return "屏幕主题切换失败";
            if (c.automatic) {
                auto seconds = time(nullptr);
                struct tm local{};
                localtime_r(&seconds, &local);
                SetHold(robot_schedule::NextChange(local, night));
            }
            break;
        }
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
