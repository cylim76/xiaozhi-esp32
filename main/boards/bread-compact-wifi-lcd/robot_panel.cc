#include "robot_panel.h"
#include "robot_mirror.h"

#include <material_symbols.h>
#include <src/misc/lv_text_private.h>

#include <algorithm>
#include <cstring>

namespace {
using A = PanelAction;
constexpr int kPadding = 8;
constexpr int kGap = 6;
constexpr int kMaxBytes = 4096;

// The 20 px common font omits 픈. The built-in basic font also lacks 클.
// Keep the original font (including live glyphs) for every character it supplies.
void SetHintFont(lv_font_t& hint, const lv_font_t* text) {
    // Two 16 x 18 Hangul syllables, 2 bits per pixel.
    static constexpr uint8_t bitmap[] = {
        // 클
        0x3f, 0xff, 0xff, 0xfc, 0x15, 0x55, 0x55, 0x6c, 0x00, 0x00, 0x00, 0x2c,
        0x3f, 0xff, 0xff, 0xfc, 0x00, 0x00, 0x00, 0x2c, 0x00, 0x00, 0x00, 0x38,
        0x00, 0x00, 0x00, 0x70, 0xff, 0xff, 0xff, 0xff, 0x55, 0x55, 0x55, 0x55,
        0x00, 0x00, 0x00, 0x00, 0x3f, 0xff, 0xff, 0xfc, 0x15, 0x55, 0x55, 0x6c,
        0x00, 0x00, 0x00, 0x2c, 0x3f, 0xff, 0xff, 0xfc, 0x39, 0x55, 0x55, 0x54,
        0x38, 0x00, 0x00, 0x00, 0x3f, 0xff, 0xff, 0xfc, 0x15, 0x55, 0x55, 0x54,
        // 픈
        0x3f, 0xff, 0xff, 0xfc, 0x17, 0x95, 0x56, 0xd4, 0x03, 0x80, 0x02, 0xc0,
        0x03, 0x80, 0x02, 0xc0, 0x03, 0x80, 0x02, 0xc0, 0x3f, 0xff, 0xff, 0xfc,
        0x15, 0x55, 0x55, 0x54, 0x00, 0x00, 0x00, 0x00, 0xff, 0xff, 0xff, 0xff,
        0x55, 0x55, 0x55, 0x55, 0x00, 0x00, 0x00, 0x00, 0x38, 0x00, 0x00, 0x00,
        0x38, 0x00, 0x00, 0x00, 0x38, 0x00, 0x00, 0x00, 0x38, 0x00, 0x00, 0x00,
        0x38, 0x00, 0x00, 0x00, 0x3f, 0xff, 0xff, 0xfc, 0x15, 0x55, 0x55, 0x54,
    };
    static constexpr lv_font_fmt_txt_glyph_dsc_t glyphs[] = {
        {}, {0, 18 * 16, 16, 18, 1, -2}, {72, 18 * 16, 16, 18, 1, -2}};
    static constexpr uint16_t offsets[] = {0, U'픈' - U'클'};
    static constexpr lv_font_fmt_txt_cmap_t cmap = {
        .range_start = U'클',
        .range_length = U'픈' - U'클' + 1,
        .glyph_id_start = 1,
        .unicode_list = offsets,
        .list_length = 2,
        .type = LV_FONT_FMT_TXT_CMAP_SPARSE_TINY,
    };
    static const lv_font_fmt_txt_dsc_t data = {
        .glyph_bitmap = bitmap, .glyph_dsc = glyphs, .cmaps = &cmap, .cmap_num = 1, .bpp = 2};
    hint.get_glyph_dsc = [](const lv_font_t* font, lv_font_glyph_dsc_t* glyph, uint32_t cp,
                            uint32_t next) {
        if (cp != U'픈' && cp != U'클')
            return false;
        lv_font_glyph_dsc_t original{};
        if (lv_font_get_glyph_dsc(font->fallback, &original, cp, next) && !original.is_placeholder)
            return false;
        return lv_font_get_glyph_dsc_fmt_txt(font, glyph, cp, next);
    };
    hint.get_glyph_bitmap = lv_font_get_bitmap_fmt_txt;
    hint.dsc = &data;
    hint.fallback = text;
    hint.line_height = text->line_height;
    hint.base_line = text->base_line;
    hint.kerning = text->kerning;
}

lv_obj_t* Box(lv_obj_t* parent) {
    auto* obj = lv_obj_create(parent);
    lv_obj_remove_style_all(obj);
    lv_obj_remove_flag(obj, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_remove_flag(obj, LV_OBJ_FLAG_CLICKABLE);
    return obj;
}
void Place(lv_obj_t* obj, int x, int y, int w, int h) {
    lv_obj_set_size(obj, w, h);
    lv_obj_set_pos(obj, x, y);
}
void Fill(lv_obj_t* obj, uint32_t rgb, lv_opa_t opacity = LV_OPA_COVER) {
    lv_obj_set_style_bg_color(obj, lv_color_hex(rgb), 0);
    lv_obj_set_style_bg_opa(obj, opacity, 0);
}
void Visible(lv_obj_t* obj, bool visible) { lv_obj_set_flag(obj, LV_OBJ_FLAG_HIDDEN, !visible); }
lv_obj_t* Label(lv_obj_t* parent, const char* text, const lv_font_t* font = nullptr) {
    auto* obj = lv_label_create(parent);
    lv_obj_remove_flag(obj, LV_OBJ_FLAG_CLICKABLE);
    if (font)
        lv_obj_set_style_text_font(obj, font, 0);
    lv_label_set_text(obj, text);
    lv_obj_center(obj);
    return obj;
}
void Slide(void* obj, int32_t x) { lv_obj_set_x(static_cast<lv_obj_t*>(obj), x); }
}  // namespace

RobotPanel::~RobotPanel() {
    if (timer_)
        lv_timer_delete(timer_);
    if (drawer_)
        lv_anim_delete(drawer_, Slide);
}

lv_obj_t* RobotPanel::Button(lv_obj_t* parent, const char* symbol, A action) {
    auto* key = Box(parent);
    lv_obj_add_flag(key, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_style_radius(key, 8, 0);
    lv_obj_set_style_opa(key, LV_OPA_60, LV_STATE_PRESSED);
    lv_obj_add_event_cb(key, Event, LV_EVENT_CLICKED, this);
    if (symbol)
        Label(key, symbol, icons_);
    if (action != A::Count)
        buttons_[static_cast<size_t>(action)] = key;
    return key;
}

void RobotPanel::ShowCode(const char* code, uint32_t duration_ms) {
    if (!code_)
        return;
    code_start_ = lv_tick_get();
    code_duration_ = duration_ms;
    const bool show = code && *code && duration_ms;
    if (show)
        lv_label_set_text_fmt(lv_obj_get_child(code_, 0),
                              chinese_labels_ ? "验证码  %s" : "Code  %s", code);
    else
        lv_label_set_text(lv_obj_get_child(code_, 0), "");
    Visible(code_, show);
    if (show)
        lv_obj_move_foreground(code_);
}

void RobotPanel::Create(lv_obj_t* screen, const lv_font_t* icons, Handler handler,
                        bool office_supported) {
    icons_ = icons;
    handler_ = handler;
    face_ = Box(screen);
    lv_obj_add_flag(face_, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(face_, Event, LV_EVENT_DRAW_MAIN, this);
    lv_obj_add_event_cb(face_, Event, LV_EVENT_DOUBLE_CLICKED, this);
    // Keep horizontal drag and tap events off the double-tap-to-talk clock.
    forecast_ = Box(face_);
    lv_obj_add_flag(forecast_, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_flag(forecast_, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_remove_flag(forecast_, LV_OBJ_FLAG_SCROLL_CHAIN);
    lv_obj_remove_flag(forecast_, LV_OBJ_FLAG_SCROLL_ELASTIC);
    lv_obj_set_scroll_dir(forecast_, LV_DIR_HOR);
    lv_obj_set_scroll_snap_x(forecast_, LV_SCROLL_SNAP_START);
    lv_obj_set_scrollbar_mode(forecast_, LV_SCROLLBAR_MODE_AUTO);
    lv_obj_set_style_width(forecast_, 3, LV_PART_SCROLLBAR);
    lv_obj_set_style_bg_opa(forecast_, LV_OPA_COVER, LV_PART_SCROLLBAR);
    lv_obj_set_style_radius(forecast_, LV_RADIUS_CIRCLE, LV_PART_SCROLLBAR);
    lv_obj_add_event_cb(forecast_, Event, LV_EVENT_CLICKED, this);
    for (int i = 0; i < ClockFace::kHours; ++i) {
        auto* cell = Box(forecast_);
        lv_obj_add_event_cb(cell, Event, LV_EVENT_DRAW_MAIN, this);
    }
    Visible(forecast_, false);
    subtitle_ = Box(screen);
    lv_obj_add_flag(subtitle_, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(subtitle_, Event, LV_EVENT_CLICKED, this);
    for (auto& line : captions_) {
        line = Label(subtitle_, "");
        lv_obj_set_style_text_align(line, LV_TEXT_ALIGN_CENTER, 0);
        lv_label_set_long_mode(line, LV_LABEL_LONG_CLIP);
    }
    meter_ = Box(subtitle_);
    if (office_supported) {
        heading_ = Label(subtitle_, "");
        position_ = Label(subtitle_, "");
        columns_ = Box(subtitle_);
        list_ = Box(subtitle_);
        lv_obj_add_flag(list_, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_add_flag(list_, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_remove_flag(list_, LV_OBJ_FLAG_SCROLL_CHAIN);
        lv_obj_remove_flag(list_, LV_OBJ_FLAG_SCROLL_ELASTIC);
        lv_obj_remove_flag(list_, LV_OBJ_FLAG_SCROLL_MOMENTUM);
        lv_obj_set_scroll_dir(list_, LV_DIR_VER);
        lv_obj_set_scrollbar_mode(list_, LV_SCROLLBAR_MODE_AUTO);
        lv_obj_set_style_width(list_, 3, LV_PART_SCROLLBAR);
        lv_obj_set_style_bg_opa(list_, LV_OPA_COVER, LV_PART_SCROLLBAR);
        lv_obj_set_style_radius(list_, LV_RADIUS_CIRCLE, LV_PART_SCROLLBAR);
        lv_obj_add_event_cb(list_, Event, LV_EVENT_SCROLL, this);
        lv_obj_add_event_cb(list_, Event, LV_EVENT_PRESSING, this);
        lv_obj_add_event_cb(subtitle_, Event, LV_EVENT_PRESSING, this);
        list_body_ = Box(list_);
        full_model_ = Label(list_body_, "");
        for (auto* obj : {heading_, position_, columns_, list_, full_model_})
            Visible(obj, false);
    }
    hint_ = Label(subtitle_, "");
    lv_obj_set_style_text_align(hint_, LV_TEXT_ALIGN_CENTER, 0);
    lv_label_set_long_mode(hint_, LV_LABEL_LONG_SCROLL_CIRCULAR);
    alert_ = Box(screen);
    lv_obj_add_flag(alert_, LV_OBJ_FLAG_CLICKABLE);
    alert_text_ = Label(alert_, "");
    lv_obj_set_style_text_align(alert_text_, LV_TEXT_ALIGN_CENTER, 0);
    lv_label_set_long_mode(alert_text_, LV_LABEL_LONG_WRAP);
    Label(Button(alert_, nullptr, A::Later), "10 min");
    Label(Button(alert_, nullptr, A::Done), "OK");
    Visible(alert_, false);
    if (office_supported) {
        // Place a separate pointer target above the standard transparent status bar.
        briefcase_ = Button(screen, nullptr, A::Count);
        lv_obj_add_event_cb(briefcase_, Event, LV_EVENT_DRAW_MAIN, this);
        Visible(briefcase_, false);
        details_ = Button(screen, nullptr, A::Count);
        auto* title = Label(details_, "");
        lv_obj_align(title, LV_ALIGN_TOP_LEFT, 12, 7);
        auto* body = Label(details_, "");
        lv_obj_add_flag(details_, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_set_scroll_dir(details_, LV_DIR_VER);
        lv_label_set_long_mode(body, LV_LABEL_LONG_WRAP);
        lv_obj_align(body, LV_ALIGN_TOP_LEFT, 12, 44);
        auto* dismiss = Label(details_, MATERIAL_SYMBOLS_CLOSE, icons_);
        lv_obj_align(dismiss, LV_ALIGN_TOP_RIGHT, -6, 5);
        Visible(details_, false);
    }
    gear_ = Button(screen, MATERIAL_SYMBOLS_SETTINGS, A::Count);
    shade_ = Button(screen, nullptr, A::Count);
    Fill(shade_, 0, LV_OPA_50);
    lv_obj_set_style_radius(shade_, 0, 0);
    lv_obj_set_size(shade_, lv_pct(100), lv_pct(100));
    drawer_ = Box(shade_);
    lv_obj_add_flag(drawer_, LV_OBJ_FLAG_CLICKABLE);
    title_ = Label(drawer_, "");
    lv_obj_align(title_, LV_ALIGN_TOP_LEFT, 10, 8);
    Button(drawer_, MATERIAL_SYMBOLS_WIFI, A::Network);
    Button(drawer_, MATERIAL_SYMBOLS_POWER_SETTINGS_NEW, A::Sleep);
    close_ = Button(drawer_, MATERIAL_SYMBOLS_CLOSE, A::Count);
    Button(drawer_, MATERIAL_SYMBOLS_STOP, A::Stop);
    Button(drawer_, MATERIAL_SYMBOLS_MIC, A::Microphone);
    Button(drawer_, MATERIAL_SYMBOLS_VOLUME_UP, A::Speaker);
    auto* night = Button(drawer_, nullptr, A::Night);
    moon_ = Box(night);
    moon_cut_ = Box(night);
    for (auto* circle : {moon_, moon_cut_}) {
        lv_obj_set_size(circle, 22, 22);
        lv_obj_set_style_radius(circle, LV_RADIUS_CIRCLE, 0);
    }
    lv_obj_center(moon_);
    lv_obj_align(moon_cut_, LV_ALIGN_CENTER, 6, -5);
    for (auto a : {A::VolumeDown, A::VolumeUp, A::Dim, A::Brighten}) {
        Label(Button(drawer_, nullptr, a), a == A::VolumeDown || a == A::Dim ? "-" : "+");
    }
    symbols_[0] = Label(drawer_, MATERIAL_SYMBOLS_VOLUME_UP, icons_);
    symbols_[1] = Label(drawer_, MATERIAL_SYMBOLS_BRIGHTNESS_6, icons_);
    for (auto& value : readout_)
        value = Label(drawer_, "");
    if (office_supported)
        Label(Button(drawer_, nullptr, A::Office), "");
    network_ = Button(screen, nullptr, A::Count);
    lv_obj_set_size(network_, lv_pct(100), lv_pct(100));
    Fill(network_, 0xffffff);
    lv_obj_set_style_text_color(network_, lv_color_black(), 0);
    info_ = Label(network_, "");
    lv_obj_set_style_text_align(info_, LV_TEXT_ALIGN_CENTER, 0);
    lv_label_set_long_mode(info_, LV_LABEL_LONG_DOT);
#if LV_USE_QRCODE
    qr_ = lv_qrcode_create(network_);
    lv_qrcode_set_light_color(qr_, lv_color_white());
    lv_qrcode_set_dark_color(qr_, lv_color_black());
    lv_qrcode_set_quiet_zone(qr_, true);
    lv_obj_remove_flag(qr_, LV_OBJ_FLAG_CLICKABLE);
#endif
    // The wake layer consumes the first tap. No action underneath should fire.
    auto* wake = Button(screen, nullptr, A::Wake);
    lv_obj_set_size(wake, lv_pct(100), lv_pct(100));
    Fill(wake, 0);
    Visible(wake, false);
    Visible(network_, false);
    Visible(shade_, false);
    code_ = Box(screen);
    Fill(code_, 0x0b1626);
    lv_obj_set_style_text_color(code_, lv_color_hex(0x91f6a6), 0);
    lv_obj_add_flag(code_, LV_OBJ_FLAG_CLICKABLE);
    lv_label_set_long_mode(Label(code_, ""), LV_LABEL_LONG_CLIP);
    Visible(code_, false);
    timer_ = lv_timer_create(Animate, 100, this);
}

void RobotPanel::Layout(int width, int height) {
    const auto* font = lv_obj_get_style_text_font(captions_[0], LV_PART_MAIN);
    // Changing only the palette must preserve the drawer and the current page.
    if (width == width_ && height == height_ && font == font_)
        return;
    font_ = font;
    SetHintFont(hint_font_, font);
    lv_obj_set_style_text_font(hint_, &hint_font_, 0);
    lv_font_glyph_dsc_t glyph{};
    chinese_labels_ = lv_font_get_glyph_dsc(font, &glyph, U'快', 0) && !glyph.is_placeholder;
    lv_label_set_text(title_, chinese_labels_ ? "快捷设置" : "Settings");
    width_ = width;
    height_ = height;
    drawer_width_ = std::min(width, 248);
    int w = drawer_width_;
    if (briefcase_) {
        Place(briefcase_, 34, 0, 42, kHeader);
        Place(details_, 6, kHeader, width - 12, height - kHeader - 6);
        lv_obj_set_size(lv_obj_get_child(details_, 1), width - 36, LV_SIZE_CONTENT);
    }
    Place(gear_, width - 44, 0, 44, kHeader);
    Place(code_, 0, 0, width, kHeader);
    Place(alert_, 0, kHeader, width, height - kHeader);
    lv_obj_set_width(alert_text_, width - 20);
    lv_obj_align(alert_text_, LV_ALIGN_CENTER, 0, -29);
    Place(Get(A::Later), 8, height - kHeader - 55, width / 2 - 12, 46);
    Place(Get(A::Done), width / 2 + 4, height - kHeader - 55, width / 2 - 12, 46);
    lv_label_set_text(lv_obj_get_child(Get(A::Later), 0), chinese_labels_ ? "稍后10分" : "10 min");
    lv_label_set_text(lv_obj_get_child(Get(A::Done), 0), chinese_labels_ ? "完成" : "OK");
    CloseDrawer();
    Place(drawer_, width - w, 0, w, height);
    Place(Get(A::Network), w - 132, 0, 44, 44);
    Place(Get(A::Sleep), w - 88, 0, 44, 44);
    Place(close_, w - 44, 0, 44, 44);
    const int key = (w - 2 * kPadding - 3 * kGap) / 4;
    const int rows = Get(A::Office) ? 4 : 3;
    const int row = (height - 48 - (rows - 1) * kGap - kPadding) / rows;
    if (auto* office = Get(A::Office))
        Place(office, kPadding, 48 + 3 * (row + kGap), w - 2 * kPadding, row);
    int x = kPadding;
    for (auto a : {A::Stop, A::Microphone, A::Speaker, A::Night}) {
        Place(Get(a), x, 48, key, row);
        x += key + kGap;
    }
    for (int i = 0; i < 2; ++i) {
        const int y = 48 + (i + 1) * (row + kGap);
        Place(Get(i ? A::Dim : A::VolumeDown), kPadding, y, key, row);
        Place(Get(i ? A::Brighten : A::VolumeUp), w - kPadding - key, y, key, row);
        lv_obj_align(symbols_[i], LV_ALIGN_LEFT_MID, w / 2 - 44, y + row / 2 - height / 2);
        lv_obj_align(readout_[i], LV_ALIGN_LEFT_MID, w / 2 - 8, y + row / 2 - height / 2);
    }
    Theme();
    Paginate();
    if (state_.network)
        ShowNetwork();
}

void RobotPanel::Theme() {
    const bool dark = state_.night;
    const auto key = dark ? 0x0c2519 : 0xe5eeea;
    const auto selected = dark ? 0x195733 : 0xbaddd1;
    Fill(drawer_, dark ? 0x031109 : 0xf9faf4);
    Fill(alert_, dark ? 0 : 0xf9faf4);
    lv_obj_set_style_text_color(alert_, lv_color_hex(dark ? 0x91f6a6 : 0x173c40), 0);
    Fill(Get(A::Later), key);
    Fill(Get(A::Done), selected);
    lv_obj_set_style_text_color(drawer_, lv_color_hex(dark ? 0x91f6a6 : 0x173c40), 0);
    for (auto a : {A::VolumeDown, A::VolumeUp, A::Dim, A::Brighten})
        Fill(Get(a), key);
    Fill(Get(A::Stop), dark ? 0x321c14 : 0xfae3db);
    lv_obj_set_style_text_color(Get(A::Stop), lv_color_hex(dark ? 0xffb18b : 0xa53523), 0);
    Fill(Get(A::Microphone), state_.muted_mic ? selected : key);
    Fill(Get(A::Speaker), state_.volume == 0 ? selected : key);
    Fill(Get(A::Night), dark ? selected : key);
    if (auto* office = Get(A::Office)) {
        Fill(details_, dark ? 0x031109 : 0x12243c);
        lv_obj_set_style_text_color(details_, lv_color_hex(dark ? 0x91f6a6 : 0xffffff), 0);
        Fill(office, state_.office ? selected : key);
        lv_label_set_text(lv_obj_get_child(office, 0),
                          chinese_labels_ ? (state_.office ? "办公助手   开" : "办公助手   关")
                                          : (state_.office ? "Office   ON" : "Office   OFF"));
    }
    Fill(moon_, dark ? 0x63f08f : 0x34626a);
    Fill(moon_cut_, dark ? selected : key);
    Fill(meter_, dark ? 0x63f08f : 0x116067);
    lv_obj_set_style_bg_color(forecast_, lv_color_hex(dark ? 0x63f08f : 0x86bfe9),
                              LV_PART_SCROLLBAR);
    lv_obj_invalidate(face_);
}

void RobotPanel::ShowNetwork() {
    const bool connected = !state_.ip.empty();
    std::string url = "http://" + state_.ip + "/";
    const bool side = width_ > height_;
    const int size = std::min(144, height_ - (side ? 12 : 130));
    bool has_qr = false;
#if LV_USE_QRCODE
    lv_qrcode_set_size(qr_, size);
    has_qr = connected && lv_qrcode_update(qr_, url.data(), url.size()) == LV_RESULT_OK;
    lv_obj_align(qr_, side ? LV_ALIGN_LEFT_MID : LV_ALIGN_TOP_MID, side ? 4 : 0, side ? 0 : 8);
    Visible(qr_, has_qr);
#endif
    const int shift = has_qr ? size + 8 : 0;
    lv_obj_set_size(info_, width_ - 12 - (side ? shift : 0), height_ - 12 - (side ? 0 : shift));
    lv_obj_align(info_, LV_ALIGN_CENTER, side ? shift / 2 : 0, side ? 0 : shift / 2);
    if (connected) {
        lv_label_set_text_fmt(info_, "%s\n%s\n%s", state_.ip.c_str(), state_.ssid.c_str(),
                              chinese_labels_ ? "点击返回" : "Tap to return");
    } else {
        lv_label_set_text(info_,
                          chinese_labels_ ? "Wi-Fi 未连接\n点击返回" : "Offline\nTap to return");
    }
}

void RobotPanel::Sync(const PanelState& state) {
    const auto& old = state_;
    if (state.network && (!old.network || state.ip != old.ip || state.ssid != old.ssid)) {
        state_.ip = state.ip;
        state_.ssid = state.ssid;
        ShowNetwork();
    }
    if (state.network || state.asleep || state.reminder_id)
        ShowOfficeDetails(false);
    if (state.network || state.asleep)
        CloseDrawer();
    Visible(network_, state.network);
    Visible(Get(A::Wake), state.asleep);
    const bool repaint = state.office != old.office || state.night != old.night ||
                         state.muted_mic != old.muted_mic || state.volume != old.volume;
    if (state.volume != old.volume || !lv_label_get_text(readout_[0])[0]) {
        const char* icon = state.volume ? MATERIAL_SYMBOLS_VOLUME_UP : MATERIAL_SYMBOLS_VOLUME_OFF;
        lv_label_set_text(lv_obj_get_child(Get(A::Speaker), 0), icon);
        lv_label_set_text(symbols_[0], icon);
        lv_label_set_text_fmt(readout_[0], "%d%%", state.volume);
    }
    if (state.brightness != old.brightness || !lv_label_get_text(readout_[1])[0])
        lv_label_set_text_fmt(readout_[1], "%d%%", state.brightness);
    if (state.muted_mic != old.muted_mic)
        lv_label_set_text(lv_obj_get_child(Get(A::Microphone), 0),
                          state.muted_mic ? MATERIAL_SYMBOLS_MIC_OFF : MATERIAL_SYMBOLS_MIC);
    if (state.listening != old.listening || state.speaking != old.speaking)
        lv_obj_invalidate(face_);
    const bool idle_changed = state.idle != old.idle;
    if (state.reminder_id != old.reminder_id || state.reminder != old.reminder)
        lv_label_set_text(alert_text_,
                          ((chinese_labels_ ? "提醒\n" : "Reminder\n") + state.reminder).c_str());
    state_ = state;
    Visible(alert_, state_.idle && state_.reminder_id && text_.empty() && !state_.asleep &&
                        !state_.network);
    if (idle_changed)
        ShowPage();
    if (repaint) {
        Theme();
        if (inventory_ && !idle_changed)
            ShowPage();
    }
}

void RobotPanel::ToggleDrawer(bool open) {
    if (!open && !drawer_open_)
        return;
    drawer_open_ = open;
    lv_anim_delete(drawer_, Slide);
    if (open) {
        ShowOfficeDetails(false);
        Visible(shade_, true);
        active_time_ = lv_tick_get();
    }
    lv_anim_t a;
    lv_anim_init(&a);
    lv_anim_set_var(&a, drawer_);
    lv_anim_set_exec_cb(&a, Slide);
    lv_anim_set_values(&a, open ? width_ : width_ - drawer_width_,
                       open ? width_ - drawer_width_ : width_);
    lv_anim_set_duration(&a, 175);
    lv_anim_set_path_cb(&a, lv_anim_path_ease_out);
    if (!open) {
        lv_anim_set_completed_cb(&a, [](lv_anim_t* anim) {
            Visible(lv_obj_get_parent(static_cast<lv_obj_t*>(anim->var)), false);
        });
    }
    lv_anim_start(&a);
}

void RobotPanel::CloseDrawer() {
    drawer_open_ = false;
    lv_anim_delete(drawer_, Slide);
    Visible(shade_, false);
}

void RobotPanel::Event(lv_event_t* e) {
    auto& p = *static_cast<RobotPanel*>(lv_event_get_user_data(e));
    auto* obj = lv_event_get_current_target_obj(e);
    if (lv_event_get_code(e) == LV_EVENT_DRAW_MAIN) {
        if (obj == p.briefcase_)
            p.DrawBriefcase(lv_event_get_layer(e));
        else if (obj == p.face_)
            p.DrawFace(lv_event_get_layer(e));
        else
            p.DrawHour(lv_event_get_layer(e), obj);
        return;
    }
    if (obj == p.list_ || (obj == p.subtitle_ && lv_event_get_code(e) == LV_EVENT_PRESSING)) {
        if (p.inventory_) {
            if (lv_event_get_code(e) == LV_EVENT_SCROLL)
                p.DrawInventoryRows();
            else if (!p.candidates_)
                p.inventory_time_ = lv_tick_get();
        }
        return;
    }
    p.active_time_ = lv_tick_get();
    if (obj == p.briefcase_ || obj == p.details_) {
        p.ShowOfficeDetails(obj == p.briefcase_ && !p.detail_open_);
    } else if (obj == p.gear_) {
        p.ToggleDrawer(true);
    } else if (obj == p.shade_ || obj == p.close_) {
        p.ToggleDrawer(false);
    } else if (obj == p.network_) {
        p.handler_(A::Network);
    } else if (obj == p.face_) {
        if (p.state_.idle && !p.state_.muted_mic)
            p.handler_(A::Talk);
    } else if (obj == p.forecast_) {
        if (auto* input = lv_indev_active()) {
            lv_point_t point;
            lv_indev_get_point(input, &point);
            p.PageForecast(point.x < p.width_ / 2 ? -1 : 1);
        }
    } else if (obj == p.subtitle_) {
        auto* input = lv_indev_active();
        if (input && p.pages() > 1) {
            lv_point_t point;
            lv_indev_get_point(input, &point);
            p.handler_(point.x < p.width_ / 2 ? A::Previous : A::Next);
        }
    } else {
        for (size_t i = 0; i < p.buttons_.size(); ++i) {
            if (obj != p.buttons_[i])
                continue;
            auto action = static_cast<A>(i);
            // A remote tap must not bypass the web form's physical screen code.
            if (action == A::Office &&
                (!lv_indev_active() || RobotMirror::IsVirtualPointer(lv_indev_active())))
                return;
            if (action == A::Stop)
                p.ToggleDrawer(false);
            p.handler_(action);
            break;
        }
    }
}

void RobotPanel::Animate(lv_timer_t* t) {
    auto& p = *static_cast<RobotPanel*>(lv_timer_get_user_data(t));
    if (p.code_visible() && lv_tick_elaps(p.code_start_) >= p.code_duration_)
        p.ShowCode(nullptr, 0);
    if (p.drawer_open_ && lv_tick_elaps(p.active_time_) >= 10000)
        p.ToggleDrawer(false);
    if (p.detail_open_ && lv_tick_elaps(p.detail_time_) >= 20000)
        p.ShowOfficeDetails(false);
    if (p.detail_open_ || p.inventory_ || p.drawer_open_ || p.state_.asleep || p.state_.network ||
        (p.state_.idle && p.text_.empty()))
        return;
    const bool blink = !p.state_.speaking && lv_tick_get() % 4800 < 150;
    if (p.state_.speaking || p.blink_ != blink) {
        p.blink_ = blink;
        p.mouth_ = !p.mouth_;
        lv_obj_invalidate(p.face_);
    }
}

void RobotPanel::DrawFace(lv_layer_t* layer) {
    if (showing_clock()) {
        DrawClock(layer);
        return;
    }
    lv_area_t area;
    lv_obj_get_coords(face_, &area);
    const int cx = (area.x1 + area.x2) / 2, cy = (area.y1 + area.y2) / 2;
    const int unit =
        std::max<int>(1, std::min(lv_area_get_width(&area) / 40, lv_area_get_height(&area) / 18));
    const auto ink = state_.night ? 0x63f08f : 0x116067;
    const auto cheek = state_.night ? 0x338959 : 0xff957a;
    const auto bg = state_.night ? 0x000000 : 0xf9faf4;
    auto block = [&](int x, int y, int w, int h, uint32_t rgb) {
        lv_draw_rect_dsc_t d;
        lv_draw_rect_dsc_init(&d);
        d.bg_color = lv_color_hex(rgb);
        lv_area_t rect{cx + x * unit, cy + y * unit, cx + (x + w) * unit - 1,
                       cy + (y + h) * unit - 1};
        lv_draw_rect(layer, &d, &rect);
    };
    const bool sad = emotion_ == "sad" || emotion_ == "crying" || emotion_ == "angry";
    const bool smile = emotion_ == "happy" || emotion_ == "laughing" || emotion_ == "funny";
    for (int eye : {-11, 11}) {
        if (blink_ || emotion_ == "sleepy") {
            block(eye - 3, -1, 6, 1, ink);
        } else if (!sad && (state_.speaking || smile)) {
            block(eye - 4, -3, 2, 3, ink);
            block(eye + 2, -3, 2, 3, ink);
            block(eye - 3, -5, 6, 2, ink);
            block(eye - 2, -6, 4, 1, ink);
        } else {
            block(eye - 2, -6, 4, 10, ink);
            block(eye - 3, -5, 6, 8, ink);
            block(eye - 2, -4, 2, 2, bg);
        }
        block(eye - 2, 5, 1, 2, cheek);
        block(eye + 1, 5, 1, 2, cheek);
    }
    if (state_.speaking) {
        block(-4, 1, 8, 2, ink);
        block(-3, 3, 6, mouth_ ? 3 : 1, ink);
        if (mouth_)
            block(-2, 6, 4, 1, ink);
    } else if (state_.listening || emotion_ == "surprised") {
        block(-2, 2, 4, 4, ink);
        block(-1, 1, 2, 6, ink);
    } else {
        block(-4, sad ? 4 : 2, 2, 2, ink);
        block(2, sad ? 4 : 2, 2, 2, ink);
        block(-2, sad ? 2 : 4, 4, 2, ink);
    }
}

void RobotPanel::Emotion(const char* name) {
    emotion_.assign(name ? name : "", name ? strnlen(name, 32) : 0);
    lv_obj_invalidate(face_);
}

void RobotPanel::ShowPreview(bool visible) {
    preview_ = visible;
    Visible(face_, !visible && !inventory_ && !querying_);
}

void RobotPanel::Message(const char* text) {
    inventory_ = false;
    stock_.clear();
    SetText(text, kMaxBytes);
}

void RobotPanel::SetText(const char* text, size_t limit) {
    if (!text)
        text = "";
    size_t n = strnlen(text, limit + 1);
    if (n > limit) {
        n = limit - 3;
        while (n && (text[n] & 0xc0) == 0x80)
            --n;
        text_.assign(text, n);
        text_ += "...";
    } else {
        text_.assign(text, n);
    }
    Paginate();
}
void RobotPanel::Remove(const char* text) {
    if (text && text_ == text)
        Message("");
}
void RobotPanel::HideSubtitles(bool hide) {
    hidden_ = hide;
    ShowPage();
}

void RobotPanel::Paginate() {
    starts_.clear();
    // Break once with LVGL's UTF-8 rules. Each visual line gets its own non-wrapping label.
    const int line = lv_font_get_line_height(font_);
    rows_ = std::clamp((height_ - kHeader - 68) / (line + 4), 1, 3);
    if (!stock_.empty())
        return ShowPage();
    lv_text_attributes_t attrs{};
    attrs.max_width = width_ - 2 * kPadding - 4;
    attrs.letter_space = lv_obj_get_style_text_letter_space(captions_[0], LV_PART_MAIN);
    for (size_t off = 0; off < text_.size();) {
        const auto n =
            lv_text_get_next_line(text_.c_str() + off, LV_TEXT_LEN_MAX, font_, nullptr, &attrs);
        if (!n)
            break;
        starts_.push_back(static_cast<uint16_t>(off));
        off += n;
    }
    page_ = 0;
    ShowPage();
}

int RobotPanel::first_hour_index() const {
    const int cell = width_ / ForecastColumns();
    return cell ? (lv_obj_get_scroll_x(forecast_) + cell / 2) / cell : 0;
}

void RobotPanel::PageForecast(int direction) {
    // Leave one hour in common so the user can follow the time across pages.
    const int cols = ForecastColumns();
    const int first =
        std::clamp(first_hour_index() + direction * (cols - 1), 0, ClockFace::kHours - cols);
    lv_obj_scroll_to_x(forecast_, first * (width_ / cols), LV_ANIM_ON);
}

bool RobotPanel::SwipeForecast(lv_point_t start, lv_point_t end) {
    const int dx = end.x - start.x;
    if (!showing_clock() || detail_open_ || drawer_open_ || state_.asleep || state_.network ||
        alert_visible() || !lv_obj_is_visible(forecast_) || !lv_obj_hit_test(forecast_, &start) ||
        std::abs(dx) < 24 || std::abs(dx) <= std::abs(end.y - start.y))
        return false;
    PageForecast(dx < 0 ? 1 : -1);
    return true;
}

void RobotPanel::Standby(const std::string& hint, const ClockFace& clock) {
    const bool ticker_changed = hint_text_ != hint || clock_.date != clock.date;
    if (clock_ != clock) {
        clock_ = clock;
        if (state_.idle && text_.empty())
            lv_obj_invalidate(face_);
    }
    if (ticker_changed) {
        hint_text_ = hint;
        if (showing_clock())
            UpdateTicker();
    }
}

void RobotPanel::UpdateTicker() {
    // Keep the time at full size. Don't reset a scrolled forecast on midnight rollover.
    std::string line = hint_text_;
    if (!clock_.date.empty()) {
        if (!line.empty())
            line += "   |   ";
        line += clock_.date;
    }
    Visible(subtitle_, !line.empty());
    Visible(hint_, !line.empty());
    lv_obj_set_width(hint_, width_ - 2 * kPadding);
    lv_label_set_text(hint_, line.c_str());
    lv_obj_align(hint_, LV_ALIGN_CENTER, 0, 0);
}

void RobotPanel::ShowPage() {
    const bool standby = showing_clock();
    for (auto* label : captions_)
        Visible(label, false);
    Visible(forecast_, standby);
    Visible(meter_, !standby && pages() > 1);
    if (!standby)
        Visible(hint_, false);
    Visible(alert_, state_.idle && state_.reminder_id && text_.empty() && !state_.asleep &&
                        !state_.network);
    lv_obj_invalidate(face_);
    Visible(face_, !inventory_ && !preview_ && !querying_);
    if (heading_) {
        Visible(heading_, inventory_ || querying_);
        Visible(position_, inventory_);
        Visible(list_, inventory_);
        Visible(columns_, inventory_ && !stock_.empty());
    }
    if (querying_ && !inventory_) {
        Visible(subtitle_, true);
        Visible(meter_, false);
        Place(subtitle_, 0, kHeader, width_, height_ - kHeader);
        lv_label_set_text(heading_, chinese_labels_ ? "正在查询库存" : "Checking stock");
        lv_obj_set_height(heading_, LV_SIZE_CONTENT);
        lv_obj_set_width(heading_, LV_SIZE_CONTENT);
        lv_obj_set_style_text_color(heading_, lv_color_hex(palette().text), 0);
        lv_obj_center(heading_);
        return;
    }
    if (inventory_) {
        LayoutInventory();
        return;
    }
    if (standby) {
        const int h = std::clamp<int>(lv_font_get_line_height(font_) + 8, 32, 40);
        const int height = height_ - kHeader - h;
        Place(face_, 0, kHeader, width_, height);
        const int strip = std::clamp(height / 3, width_ > height_ ? 69 : 78, 96);
        const int cell = width_ / ForecastColumns();
        Place(forecast_, 0, height - strip, width_, strip);
        for (int i = 0; i < ClockFace::kHours; ++i) {
            auto* item = lv_obj_get_child(forecast_, i);
            Place(item, i * cell, 0, cell, strip);
            // LVGL may snap the final hour to the left edge, leaving the rest empty.
            lv_obj_set_flag(item, LV_OBJ_FLAG_SNAPPABLE,
                            i <= ClockFace::kHours - ForecastColumns());
        }
        lv_obj_scroll_to_x(forecast_, 0, LV_ANIM_OFF);
        Place(subtitle_, 0, height_ - h, width_, h);
        UpdateTicker();
        return;
    }
    const int row_height = lv_font_get_line_height(font_) + 4;
    const int first = page_ * rows_;
    const int count = pages() ? std::min(rows_, static_cast<int>(starts_.size()) - first) : 0;
    const int reserved = pages() > 1 ? rows_ : count;
    const int h = pages() ? reserved * row_height + 18 : 0;
    Place(face_, 0, kHeader, width_, height_ - kHeader - h);
    Visible(subtitle_, h > 0);
    if (!h)
        return;
    Place(subtitle_, 0, height_ - h, width_, h);
    const int top = 6 + (reserved - count) * row_height / 2;
    for (int i = 0; i < count; ++i) {
        const int line = first + i;
        const auto off = starts_[line];
        size_t end =
            static_cast<size_t>(line + 1) < starts_.size() ? starts_[line + 1] : text_.size();
        while (end > off &&
               (text_[end - 1] == '\r' || text_[end - 1] == '\n' || text_[end - 1] == ' '))
            --end;
        auto* label = captions_[i];
        lv_label_set_long_mode(label, LV_LABEL_LONG_CLIP);
        lv_obj_set_style_text_align(label, LV_TEXT_ALIGN_CENTER, 0);
        lv_obj_set_style_bg_opa(label, LV_OPA_TRANSP, 0);
        lv_obj_remove_local_style_prop(label, LV_STYLE_TEXT_COLOR, 0);
        lv_obj_set_size(label, width_ - 2 * kPadding, row_height);
        lv_label_set_text(label, text_.substr(off, end - off).c_str());
        lv_obj_align(label, LV_ALIGN_TOP_MID, 0, top + i * row_height);
        Visible(label, true);
    }
    Visible(meter_, pages() > 1);
    if (pages() > 1) {
        const int bar = std::max(5, 48 / pages());
        Place(meter_, (width_ - 48) / 2 + page_ * (48 - bar) / (pages() - 1), h - 7, bar, 3);
    }
    page_time_ = lv_tick_get();
}

bool RobotPanel::TurnPage(int delta) {
    if (!pages() || page_ + delta < 0 || page_ + delta >= pages())
        return false;
    page_ += delta;
    ShowPage();
    return true;
}

void RobotPanel::Tick() {
    if (inventory_) {
        if (lv_tick_elaps(inventory_time_) >= (candidates_ ? 90000u : 30000u))
            Message("");
        return;
    }
    if (!state_.asleep && !drawer_open_ && !detail_open_ && !state_.network && page() < pages() &&
        lv_tick_elaps(page_time_) >= 4500u)
        TurnPage(1);
}
