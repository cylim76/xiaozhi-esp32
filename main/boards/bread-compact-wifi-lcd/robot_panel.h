#pragma once

#include <lvgl.h>
#include "robot_clock_face.h"

#include <array>
#include <string>
#include <vector>

// All methods run with the LVGL lock held. Actions leave LVGL via Application::Schedule.
enum class PanelAction {
    Stop,
    Microphone,
    Speaker,
    Night,
    VolumeDown,
    VolumeUp,
    Dim,
    Brighten,
    Network,
    Sleep,
    Wake,
    Talk,
    Previous,
    Next,
    AutoNight,
    Brightness,
    Later,
    Done,
    Office,
    Count
};

struct PanelState {
    bool office = false;
    int volume = 0;
    int brightness = 75;
    bool muted_mic = false;
    bool night = false;
    bool automatic = false;
    bool override_active = false;
    bool clock_valid = false;
    bool asleep = false;
    bool network = false;
    bool listening = false;
    bool speaking = false;
    bool idle = false;
    int reminder_id = 0;
    std::string reminder;
    int page = 0;
    int pages = 0;
    std::string ssid;
    std::string ip;
    bool operator==(const PanelState&) const = default;
};

class RobotPanel {
public:
    using Handler = void (*)(PanelAction);
    struct Palette {
        uint32_t bg, text;
    };
    bool showing_clock() const { return state_.idle && text_.empty() && !hidden_; }
    Palette palette() const {
        if (state_.night)
            return {0, 0x91f6a6};
        return showing_clock() ? Palette{0x0b1626, 0xffffff} : Palette{0xf9faf4, 0x173c40};
    }
    void Create(lv_obj_t* screen, const lv_font_t* icons, Handler handler,
                bool office_supported = false);
    void ShowCode(const char* digits, uint32_t duration_ms);
    bool chinese_labels() const { return chinese_labels_; }
    bool code_visible() const { return code_ && !lv_obj_has_flag(code_, LV_OBJ_FLAG_HIDDEN); }
    void Layout(int width, int height);
    void Sync(const PanelState& state);
    void Message(const char* text);
    void Remove(const char* text);
    void Emotion(const char* name);
    void ShowPreview(bool visible);
    void HideSubtitles(bool hide);
    bool TurnPage(int delta);
    void Standby(const std::string& hint, const ClockFace& clock);
    bool SwipeForecast(lv_point_t start, lv_point_t end);
    int first_hour_index() const;
    bool alert_visible() const { return alert_ && !lv_obj_has_flag(alert_, LV_OBJ_FLAG_HIDDEN); }
    void Tick();
    bool asleep() const { return state_.asleep; }
    bool network() const { return state_.network; }
    bool drawer_open() const { return drawer_open_; }
    bool ready() const { return face_ != nullptr; }
    int page() const { return pages() ? page_ + 1 : 0; }
    int pages() const {
        return hidden_ ? 0 : (static_cast<int>(starts_.size()) + rows_ - 1) / rows_;
    }
    void CloseDrawer();
    ~RobotPanel();

private:
    static void Event(lv_event_t* e);
    static void Animate(lv_timer_t* t);
    void DrawFace(lv_layer_t* layer);
    void DrawClock(lv_layer_t* layer);
    void DrawHour(lv_layer_t* layer, lv_obj_t* cell);
    int ForecastColumns() const { return width_ > height_ ? 5 : 4; }
    void PageForecast(int direction);
    void Paginate();
    void ShowPage();
    void UpdateTicker();
    void Theme();
    void ShowNetwork();
    void ToggleDrawer(bool open);
    lv_obj_t* Button(lv_obj_t* parent, const char* symbol, PanelAction action);
    lv_obj_t* Get(PanelAction a) const { return buttons_[static_cast<size_t>(a)]; }
    std::array<lv_obj_t*, static_cast<size_t>(PanelAction::Count)> buttons_{};
    lv_obj_t* forecast_ = nullptr;
    lv_obj_t *face_ = nullptr, *subtitle_ = nullptr, *meter_ = nullptr;
    std::array<lv_obj_t*, 3> captions_{};
    int rows_ = 3;
    lv_obj_t *hint_ = nullptr, *alert_ = nullptr, *alert_text_ = nullptr;
    lv_obj_t *gear_ = nullptr, *shade_ = nullptr, *drawer_ = nullptr, *close_ = nullptr;
    lv_obj_t* code_ = nullptr;
    uint32_t code_start_ = 0, code_duration_ = 0;
    lv_obj_t *title_ = nullptr, *moon_ = nullptr, *moon_cut_ = nullptr;
    lv_obj_t *network_ = nullptr, *info_ = nullptr, *qr_ = nullptr;
    lv_obj_t *readout_[2]{}, *symbols_[2]{};
    lv_timer_t* timer_ = nullptr;
    const lv_font_t* icons_ = nullptr;
    const lv_font_t* font_ = nullptr;
    lv_font_t hint_font_{};
    bool chinese_labels_ = false;
    Handler handler_ = nullptr;
    PanelState state_;
    int width_ = 0, height_ = 0, drawer_width_ = 0, page_ = 0;
    bool hidden_ = false, blink_ = false, mouth_ = false, drawer_open_ = false;
    uint32_t page_time_ = 0, active_time_ = 0;
    std::vector<uint16_t> starts_;
    std::string text_;
    std::string emotion_;
    std::string hint_text_;
    ClockFace clock_;
};
