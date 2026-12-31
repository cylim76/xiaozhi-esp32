// Native LVGL test. See docs/TESTING.md for the build commands.
#include "robot_cst836u.h"
#include "robot_mirror.h"
#include "robot_panel.h"
#include "robot_schedule.h"

#include <material_symbols.h>
#include <cstring>

#ifdef NDEBUG
#undef NDEBUG
#endif
#include <cassert>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <string>
#include <tuple>

LV_FONT_DECLARE(font_noto_sans_basic_20_4);
LV_FONT_DECLARE(font_material_symbols_30_4);

namespace {
using A = PanelAction;
A last = A::Count;
lv_point_t native;
bool pressed;
int width, height;
lv_indev_t* input;
RobotMirror* web = nullptr;
uint16_t hardware[RobotMirror::kPixels]{};
bool private_screen = false;
uint32_t last_layout = 0;

uint32_t Frame() {
    using Result = RobotMirror::Result;
    RobotMirror::Packet packet;
    if (web->Poll(0, packet) == Result::Pending) {
        lv_refr_now(nullptr);
        assert(web->Poll(0, packet) == Result::Frame);
    }
    assert(packet.data);
    auto* h = static_cast<RobotMirror::Header*>(packet.data.get());
    assert(h->width == width && h->height == height);
    assert(h->sequence && h->layout);
    auto layout = h->layout;
    assert(web->Poll(h->sequence, packet) == Result::Unchanged);
    if (h->format == 2) {
        assert(packet.size == sizeof(*h));
    } else {
        assert(packet.size == sizeof(*h) + sizeof(hardware));
        assert(!std::memcmp(h + 1, hardware, sizeof(hardware)));
        packet.Compress();
        h = static_cast<RobotMirror::Header*>(packet.data.get());
        if (h->format == 1) {
            const auto* runs = reinterpret_cast<const uint16_t*>(h + 1);
            size_t pos = 0;
            for (size_t n = 0; n < (packet.size - sizeof(*h)) / 4; ++n) {
                const auto count = *runs++;
                const auto color = *runs++;
                for (int i = 0; i < count; ++i) {
                    assert(pos < RobotMirror::kPixels && hardware[pos] == color);
                    ++pos;
                }
            }
            assert(pos == RobotMirror::kPixels);
        }
    }
    return layout;
}

void MoveTo(int x, int y) {
    // Invert the native -> display mapping. Feed physical (portrait) coordinates.
    switch (lv_display_get_rotation(nullptr)) {
        case LV_DISPLAY_ROTATION_0:
            native = {x, y};
            break;
        case LV_DISPLAY_ROTATION_90:
            native = {y, 319 - x};
            break;
        case LV_DISPLAY_ROTATION_180:
            native = {239 - x, 319 - y};
            break;
        case LV_DISPLAY_ROTATION_270:
            native = {239 - y, x};
            break;
    }
}

void Tap(int x, int y) {
    if (web) {
        using Result = RobotMirror::Result;
        last = A::Count;
        lv_obj_update_layout(lv_screen_active());
        lv_refr_now(nullptr);
        last_layout = Frame();
        assert(web->Tap(last_layout, width, 0) == Result::Stale);
        assert(web->Tap(last_layout, 0, height) == Result::Stale);
        assert(web->Tap(last_layout + 1, x, y) == Result::Stale);
        assert(web->Tap(last_layout, x, y) == Result::Unchanged);
        assert(web->Tap(last_layout, x, y) == Result::Stale);
        lv_tick_inc(40);
        lv_timer_handler();
        return;
    }
    MoveTo(x, y);
    last = A::Count;
    lv_obj_update_layout(lv_screen_active());
    pressed = true;
    lv_tick_inc(50);
    lv_indev_read(input);
    pressed = false;
    lv_tick_inc(40);
    lv_indev_read(input);
}

void Advance(int ms) {
    lv_tick_inc(ms);
    lv_timer_handler();
    lv_obj_update_layout(lv_screen_active());
}

void Drag(int from, int to, int y) {
    last = A::Count;
    pressed = true;
    for (int i = 0; i <= 12; ++i) {
        MoveTo(from + (to - from) * i / 12, y);
        lv_tick_inc(30);
        lv_indev_read(input);
    }
    pressed = false;
    lv_tick_inc(30);
    lv_indev_read(input);
    for (int i = 0; i < 40; ++i)
        Advance(20);
    assert(last == A::Count);
}

lv_obj_t* FindLabel(lv_obj_t* parent, const char* text) {
    for (unsigned i = 0; i < lv_obj_get_child_count(parent); ++i) {
        auto* obj = lv_obj_get_child(parent, i);
        if (lv_obj_check_type(obj, &lv_label_class) && lv_obj_is_visible(obj) &&
            std::strcmp(lv_label_get_text(obj), text) == 0)
            return obj;
        if (auto* match = FindLabel(obj, text))
            return match;
    }
    return nullptr;
}

int DragInventory(lv_obj_t* list, int distance) {
    assert(!web);
    last = A::Count;
    lv_obj_update_layout(lv_screen_active());
    lv_area_t bounds;
    lv_obj_get_coords(list, &bounds);
    const int y = distance > 0 ? bounds.y2 - 5 : bounds.y1 + 5;
    pressed = true;
    for (int i = 0; i <= 10; ++i) {
        MoveTo(width / 2, y - distance * i / 10);
        lv_tick_inc(24);
        lv_indev_read(input);
    }
    int offset = lv_obj_get_scroll_y(list);
    pressed = false;
    lv_tick_inc(24);
    lv_indev_read(input);
    for (int i = 0; i < 24; ++i)
        Advance(20);
    assert(last == A::Count && lv_obj_get_scroll_y(list) == offset);
    return offset;
}

void Capture(const char* name, int angle) {
    if (!getenv("PANEL_SNAPSHOTS"))
        return;
    if (web) {
        Frame();
        RobotMirror::Packet packet;
        assert(web->Poll(0, packet) == RobotMirror::Result::Frame);
        packet.Compress();
        std::ofstream file(std::string(name) + std::to_string(angle) + ".screen", std::ios::binary);
        file.write(static_cast<const char*>(packet.data.get()), packet.size);
    }
    auto* image = lv_snapshot_take(lv_screen_active(), LV_COLOR_FORMAT_RGB888);
    assert(image);
    std::ofstream file(std::string(name) + std::to_string(angle) + ".ppm", std::ios::binary);
    file << "P6\n" << width << " " << height << "\n255\n";
    for (int y = 0; y < height; ++y) {
        auto* pixels = image->data + y * image->header.stride;
        for (int x = 0; x < width; ++x, pixels += 3) {
            file.put(pixels[2]);
            file.put(pixels[1]);
            file.put(pixels[0]);
        }
    }
    lv_draw_buf_destroy(image);
}

void CheckSchedule() {
    using namespace robot_schedule;
    auto at = [](int day, int hour, int minute) {
        std::tm local{};
        local.tm_year = 126;
        local.tm_mon = 11;
        local.tm_mday = day;
        local.tm_hour = hour;
        local.tm_min = minute;
        local.tm_isdst = -1;
        return local;
    };
    auto resolve = [](std::tm local, bool night, int32_t& until) {
        const auto seconds = std::mktime(&local);
        return Resolve(local, seconds, night, until);
    };
    int32_t hold = NextChange(at(31, 20, 0), true);
    const int32_t persisted = hold;
    assert(resolve(at(31, 20, 1), true, hold));
    assert(resolve(at(31, 22, 0), true, hold));
    hold = persisted;
    assert(resolve(at(32, 6, 59), true, hold));
    assert(!resolve(at(32, 7, 0), true, hold));
    assert(!hold);
    assert(resolve(at(32, 22, 0), false, hold));

    hold = NextChange(at(23, 0, 0), false);
    assert(!resolve(at(23, 0, 1), false, hold));
    assert(!resolve(at(23, 7, 0), false, hold));
    assert(!resolve(at(23, 21, 59), false, hold));
    assert(resolve(at(23, 22, 0), false, hold));
    assert(!hold);
    hold = NextChange({}, false);
    assert(hold == kAwaitClock);
    assert(!resolve(at(23, 23, 0), false, hold));
    assert(!resolve(at(24, 21, 59), false, hold));
    assert(resolve(at(24, 22, 0), false, hold));
    assert(!hold);
}
}  // namespace

int main(int argc, char**) {
    CheckSchedule();
    lv_point_t point{};
    assert(cst836u::Decode({1, 0x80, 239, 0x11, 63}, point));
    assert(point.x == 239 && point.y == 319);
    assert(!cst836u::Decode({1, 0x40, 1, 0, 1}, point));
    assert(!cst836u::Decode({1, 0xc0, 1, 0, 1}, point));
    assert(!cst836u::Decode({1, 0, 240, 0, 0}, point));
    assert(!cst836u::Decode({1, 0, 0, 1, 64}, point));
    assert(!cst836u::Decode({2, 0, 1, 0, 1}, point));
    lv_init();
    auto* display = lv_display_create(240, 320);
    lv_display_set_color_format(display, LV_COLOR_FORMAT_RGB565);
    static uint8_t buffer[240 * 20 * 2];
    lv_display_set_buffers(display, buffer, nullptr, sizeof(buffer),
                           LV_DISPLAY_RENDER_MODE_PARTIAL);
    lv_display_set_flush_cb(display, [](lv_display_t* d, const lv_area_t* a, uint8_t* src) {
        const int w = lv_display_get_horizontal_resolution(d);
        for (int y = a->y1; y <= a->y2; ++y) {
            std::memcpy(hardware + y * w + a->x1, src, lv_area_get_width(a) * 2);
            src += lv_display_get_buf_active(d)->header.stride;
        }
        lv_display_flush_ready(d);
    });
    input = lv_indev_create();
    lv_indev_set_type(input, LV_INDEV_TYPE_POINTER);
    lv_indev_set_display(input, display);
    lv_indev_set_mode(input, LV_INDEV_MODE_EVENT);
    lv_indev_set_read_cb(input, [](lv_indev_t*, lv_indev_data_t* data) {
        const cst836u::Report report{
            static_cast<uint8_t>(pressed), 0, static_cast<uint8_t>(native.x),
            static_cast<uint8_t>(native.y >> 8), static_cast<uint8_t>(native.y)};
        data->state =
            cst836u::Decode(report, data->point) ? LV_INDEV_STATE_PRESSED : LV_INDEV_STATE_RELEASED;
    });
    lv_obj_set_style_text_font(lv_screen_active(), &font_noto_sans_basic_20_4, 0);
    {
        RobotPanel panel;
        auto theme = [&panel] {
            const auto colors = panel.palette();
            lv_obj_set_style_bg_color(lv_screen_active(), lv_color_hex(colors.bg), 0);
            lv_obj_set_style_text_color(lv_screen_active(), lv_color_hex(colors.text), 0);
        };
        panel.Create(
            lv_screen_active(), &font_material_symbols_30_4, [](A action) { last = action; }, true);
        RobotMirror mirror;
        if (argc > 1) {
            web = &mirror;
            web->Attach(
                display,
                [](void* context) {
                    auto& p = *static_cast<RobotPanel*>(context);
                    using View = RobotMirror::View;
                    if (private_screen || p.code_visible() || p.inventory_visible())
                        return View::Private;
                    if (p.alert_visible())
                        return View::Reminder;
                    if (p.asleep())
                        return View::Sleep;
                    if (p.network())
                        return View::Network;
                    if (p.drawer_open())
                        return View::Drawer;
                    return p.office_detail_visible() ? View::Office : View::Main;
                },
                &panel);
        }
        for (int i = 0; i < 4; ++i) {
            lv_display_set_rotation(display, static_cast<lv_display_rotation_t>(i));
            if (web)
                assert(web->Tap(last_layout, 1, 1) == RobotMirror::Result::Stale);
            width = lv_display_get_horizontal_resolution(display);
            height = lv_display_get_vertical_resolution(display);
            panel.Layout(width, height);
            PanelState state;
            state.night = true;
            state.volume = 45;
            state.speaking = true;
            panel.Sync(state);
            theme();
            panel.Message("abc\n123\n456\n789\nabc\ndef\nxyz");
            assert(panel.pages() == 3 && panel.page() == 1);
            Advance(200);
            Capture("face", i);
            if (web) {
                const auto layout = Frame();
                private_screen = true;
                RobotMirror::Packet packet;
                assert(web->Tap(layout, 1, 1) == RobotMirror::Result::Stale);
                assert(web->Poll(0, packet) == RobotMirror::Result::Blocked);
                assert(!packet.data);
                private_screen = false;
                assert(Frame() != layout);
            }
            Tap(width - 16, height - 40);
            assert(last == A::Next);
            assert(panel.TurnPage(1));
            Tap(16, height - 40);
            assert(last == A::Previous);
            assert(panel.TurnPage(-1));
            assert(!panel.TurnPage(-1));
            Advance(4600);
            if (web)
                assert(web->Tap(last_layout, 1, 1) == RobotMirror::Result::Stale);
            panel.Tick();
            assert(panel.page() == 2);
            panel.HideSubtitles(true);
            assert(!panel.pages());
            panel.HideSubtitles(false);
            panel.Remove("different");
            assert(panel.pages() == 3);
            Tap(width - 20, 20);
            Advance(300);
            Capture("drawer", i);
            state.night = false;
            panel.Sync(state);
            theme();
            panel.Layout(width, height);
            assert(panel.page() == 2);
            int left = std::max(0, width - 248);
            int row = (height - 74) / 4;
            int step = (width - left - 34) / 4 + 6;
            for (auto [action, x, y] : {std::tuple{A::Microphone, left + step + 32, 48 + row / 2},
                                        {A::Speaker, left + 2 * step + 32, 48 + row / 2},
                                        {A::Night, width - 32, 48 + row / 2},
                                        {A::VolumeDown, left + 32, 54 + row + row / 2},
                                        {A::VolumeUp, width - 32, 54 + row + row / 2},
                                        {A::Dim, left + 32, 60 + row * 2 + row / 2},
                                        {A::Brighten, width - 32, 60 + row * 2 + row / 2},
                                        {A::Office, width - 80, height - 28},
                                        {A::Sleep, width - 66, 20},
                                        {A::Network, width - 110, 20},
                                        {A::Stop, left + 32, 48 + row / 2}}) {
                Tap(x, y);
                assert(last == (web && action == A::Office ? A::Count : action));
            }
            Advance(250);
            Tap(width - 20, 20);
            Advance(11000);
            Advance(300);
            Tap(width - 32, height - 30);
            assert(last != A::Brighten);
            panel.Message("你好！Hi ESP\n我在听，请说\n现在开始了\n下一页");
            Advance(140);
            assert(panel.pages() == 2);
            Capture("lines", i);
            int seen = 0, previous = 0;
            for (unsigned k = 0; k < lv_obj_get_child_count(lv_screen_active()); ++k) {
                auto* parent = lv_obj_get_child(lv_screen_active(), k);
                for (unsigned j = 0; j < lv_obj_get_child_count(parent); ++j) {
                    auto* label = lv_obj_get_child(parent, j);
                    if (!lv_obj_check_type(label, &lv_label_class) || !lv_obj_is_visible(label))
                        continue;
                    const std::string text = lv_label_get_text(label);
                    if (text != "你好！Hi ESP" && text != "我在听，请说" && text != "现在开始了")
                        continue;
                    lv_area_t box, parent_box;
                    lv_obj_get_coords(label, &box);
                    lv_obj_get_coords(parent, &parent_box);
                    assert(box.y1 > previous && box.y1 > parent_box.y1 && box.y2 < parent_box.y2 &&
                           box.y2 < height);
                    assert(
                        lv_area_get_height(&box) >=
                        lv_font_get_line_height(lv_obj_get_style_text_font(label, LV_PART_MAIN)));
                    previous = box.y2;
                    ++seen;
                }
            }
            assert(seen == 3);
            panel.Message("你好\n测试\n你好\n测试");
            assert(panel.pages() == 2);
            std::string large;
            for (int j = 0; j < 700; ++j)
                large += "你好";
            panel.Message(large.c_str());
            assert(panel.pages() > 2);
            while (panel.TurnPage(1)) {
            }
            assert(panel.page() == panel.pages());
            state.network = true;
            state.ip = "192.0.2.12";
            state.ssid = "Test Wi-Fi";
            panel.Sync(state);
            Advance(250);
            Capture("network", i);
            Tap(width / 2, height / 2);
            assert(last == A::Network);
            state.network = false;
            state.asleep = true;
            panel.Sync(state);
            Tap(width - 20, 20);
            assert(last == A::Wake);
            state.asleep = false;
            state.speaking = false;
            state.idle = true;
            panel.Sync(state);
            panel.Message("");
            Advance(1000);
            Tap(width / 2, height / 2);
            Tap(width / 2, height / 2);
            assert(last == A::Talk);
            ClockFace face{
                13,
                0,
                {16, 1, true},
                {{{16, 0, true}, {14, 2, true}, {12, 61, false}, {11, 3, false}, {10, 0, false}}}};
            for (int j = 5; j < ClockFace::kHours; ++j)
                face.hourly[j] = {static_cast<int16_t>(15 - j), static_cast<int16_t>(j % 4), false};
            assert(face.HourAt(0) == 13 && face.HourAt(11) == 0 && face.HourAt(12) == 1);
            face.date = "12/31 Thu";
            panel.Standby("请说：你好 / Hi ESP", face);
            theme();
            assert(panel.palette().bg == 0x0b1626 && panel.palette().text == 0xffffff);
            Advance(500);
            assert(!panel.pages());
            auto label = [](const char* text) {
                lv_obj_update_layout(lv_screen_active());
                return FindLabel(lv_screen_active(), text);
            };
            assert(label("请说：你好 / Hi ESP   |   12/31 Thu"));
            Capture("clock", i);
            auto full = face;
            full.hour = 8;
            full.minute = 58;
            panel.Standby("请说：你好 / Hi ESP", full);
            Advance(100);
            Capture("digits", i);
            panel.Standby("请说：你好 / Hi ESP", face);
            panel.ShowCode("0052", 60000);
            Advance(500);
            assert(panel.code_visible() && label("Code  0052"));
            if (web) {
                RobotMirror::Packet packet;
                assert(web->Poll(0, packet) == RobotMirror::Result::Blocked);
                assert(!packet.data);
            } else {
                Capture("code", i);
            }
            panel.ShowCode(nullptr, 0);
            assert(!panel.code_visible());
            panel.ShowCode("0008", 400);
            Advance(510);
            assert(!panel.code_visible());
            if (web)
                Frame();
            const int y = height - 72;
            const int columns = width == 240 ? 4 : 5;
            const int end = ClockFace::kHours - columns;
            assert(panel.first_hour_index() == 0);
            assert(!panel.SwipeForecast({170, 60}, {45, 60}));
            assert(!panel.SwipeForecast({170, y}, {169, y - 50}));
            if (!web) {
                Drag(width - 35, width / 2, y);
                assert(panel.first_hour_index() > 0 && panel.first_hour_index() <= end);
                const int shifted = panel.first_hour_index();
                face.minute++;
                panel.Standby("请说：你好 / Hi ESP", face);
                assert(panel.first_hour_index() == shifted);
                for (int j = 0; j < 6; ++j)
                    Drag(width - 24, 24, y);
                assert(panel.first_hour_index() == end);
                for (int j = 0; j < 6; ++j)
                    Drag(24, width - 24, y);
                assert(panel.first_hour_index() == 0);
            }
            for (int first = 0; first < end; first += columns - 1) {
                if (web) {
                    auto layout = Frame();
                    assert(web->CanTouch(layout, 35, y));
                    assert(!web->CanTouch(layout + 1, 35, y));
                    assert(!web->CanTouch(layout, width, y));
                    assert(panel.SwipeForecast({width - 35, y}, {35, y}));
                } else {
                    Tap(width - 30, y);
                    assert(last == A::Count);
                }
                for (int j = 0; j < 30; ++j)
                    Advance(20);
                assert(panel.first_hour_index() == first + columns - 1);
            }
            Capture("later", i);
            auto tomorrow = face;
            tomorrow.date = "01/01 Fri";
            panel.Standby("请说：你好 / Hi ESP", tomorrow);
            Advance(80);
            assert(panel.first_hour_index() == end && label("请说：你好 / Hi ESP   |   01/01 Fri"));
            panel.Standby("", face);
            assert(label("12/31 Thu") && panel.first_hour_index() == end);
            panel.Standby("请说：你好 / Hi ESP", face);
            Tap(width - 20, y);
            Advance(600);
            assert(last == A::Count && panel.first_hour_index() == end);
            if (!web) {
                Drag(35, width - 35, y);
                assert(panel.first_hour_index() < end);
            }
            for (int j = 0; j < 4; ++j) {
                Tap(24, y);
                for (int k = 0; k < 30; ++k)
                    Advance(20);
                assert(last == A::Count);
            }
            assert(panel.first_hour_index() == 0);
            Advance(1000);
            Tap(width / 2, 75);
            Tap(width / 2, 75);
            assert(last == A::Talk);
            panel.Standby("请说：你好 / 오픈클로", face);
            Advance(200);
            bool checked_korean = false;
            auto* root = lv_screen_active();
            for (unsigned k = 0; k < lv_obj_get_child_count(root); ++k) {
                auto* parent = lv_obj_get_child(root, k);
                for (unsigned j = 0; j < lv_obj_get_child_count(parent); ++j) {
                    auto* obj = lv_obj_get_child(parent, j);
                    if (!lv_obj_check_type(obj, &lv_label_class) || !lv_obj_is_visible(obj) ||
                        !std::strstr(lv_label_get_text(obj), "오픈클로"))
                        continue;
                    auto* font = lv_obj_get_style_text_font(obj, LV_PART_MAIN);
                    for (char32_t ch : {U'오', U'픈', U'클', U'로'}) {
                        lv_font_glyph_dsc_t glyph{};
                        assert(lv_font_get_glyph_dsc(font, &glyph, ch, 0));
                        assert(!glyph.is_placeholder && glyph.box_w && glyph.box_h && glyph.adv_w);
                    }
                    checked_korean = true;
                }
            }
            assert(checked_korean);
            Capture("korean", i);
            panel.Standby("请说：你好 / Hi ESP", face);
            Advance(100);
            state.night = true;
            panel.Sync(state);
            theme();
            Advance(160);
            assert(panel.palette().bg == 0 && panel.palette().text == 0x91f6a6);
            Capture("clocknight", i);
            state.night = false;
            panel.Sync(state);
            theme();
            Advance(8100);
            panel.Tick();
            assert(label("请说：你好 / Hi ESP   |   12/31 Thu"));
            panel.Message("Warning");
            theme();
            assert(panel.palette().bg == 0xf9faf4 && panel.palette().text == 0x173c40);
            Advance(100);
            assert(label("Warning") && !label("请说：你好 / Hi ESP   |   12/31 Thu"));
            panel.Message("");
            panel.Standby("New word", face);
            Advance(100);
            assert(label("New word   |   12/31 Thu"));
            state.reminder_id = 1;
            state.reminder = "Drink water";
            panel.Sync(state);
            Advance(90);
            assert(panel.alert_visible());
            assert(!panel.SwipeForecast({170, y}, {45, y}));
            Tap(40, height - 25);
            assert(last == A::Later);
            Tap(width - 40, height - 25);
            assert(last == A::Done);
            state.reminder_id = 0;
            state.reminder.clear();
            panel.Standby("", {});
            state.muted_mic = true;
            panel.Sync(state);
            Advance(1000);
            Tap(width / 2, height / 2);
            Tap(width / 2, height / 2);
            assert(last == A::Count);
            state.muted_mic = false;
            panel.Sync(state);
            panel.Standby("请说：你好 / Hi ESP", face);
            theme();
            // Simulate the separate left-hand Wi-Fi label supplied by the base LCD.
            auto* wifi = lv_label_create(lv_screen_active());
            lv_obj_set_style_text_font(wifi, &font_material_symbols_30_4, 0);
            lv_label_set_text(wifi, MATERIAL_SYMBOLS_WIFI);
            lv_obj_align(wifi, LV_ALIGN_TOP_LEFT, 6, 5);
            lv_obj_move_background(wifi);
            office_inventory::Status status;
            status.enabled = true;
            status.configured = true;
            status.device = "1234abcd";
            auto badge = [&](const char* name, uint32_t rgb) {
                status.state = name;
                panel.UpdateOffice(status);
                theme();
                Advance(130);
                lv_refr_now(nullptr);
                assert(hardware[18 * width + 48] == lv_color_to_u16(lv_color_hex(rgb)));
            };
            status.detail = "TLS: check the server certificate and clock.";
            badge("retrying", 0xffb829);
            badge("offline", 0xff5656);
            Capture("offline", i);
            Tap(55, 22);
            assert(panel.office_detail_visible() && !panel.drawer_open());
            assert(label("ID  1234abcd\nTLS: check the server certificate and clock."));
            assert(!panel.SwipeForecast({width - 20, height - 70}, {25, height - 70}));
            Advance(100);
            Capture("error", i);
            status.detail.clear();
            badge("pending", 0xffb829);
            assert(label("Pending"));
            Tap(width / 2, 110);
            assert(!panel.office_detail_visible());
            badge("approved", 0x19bd7e);
            Capture("online", i);
            status.last_error = "HTTP 503";
            panel.UpdateOffice(status);
            Tap(55, 20);
            assert(label("ID  1234abcd\nLast error\nHTTP 503"));
            status.last_was_check = true;
            panel.UpdateOffice(status);
            assert(label("ID  1234abcd\nLast check failed\nHTTP 503"));
            Advance(20100);
            assert(!panel.office_detail_visible());
            status.last_error.clear();
            badge("querying", 0x348aff);
            assert(label("Checking stock") && !panel.showing_clock());
            Capture("query", i);
            panel.Inventory(
                "在 2026-07-29 的 GERP 库存快照中找到 2 个型号。请回复编号。\n\n"
                "1. SYN3160A\n2. SYN3160B",
                true);
            badge("approved", 0x19bd7e);
            theme();
            Advance(100);
            assert(panel.inventory_visible() && !panel.showing_clock());
            assert(label("1. SYN3160A") && label("2. SYN3160B") && label("2026-07-29"));
            if (web) {
                RobotMirror::Packet packet;
                assert(web->Poll(0, packet) == RobotMirror::Result::Blocked && !packet.data);
            } else {
                Capture("candidates", i);
            }
            Advance(31000);
            panel.Tick();
            assert(panel.inventory_visible());
            panel.Inventory(
                "SYN3160B · 系统可用库存\n来源：GERP 测试，快照时间 2026-07-29T00:00:00+08:00。\n"
                "系统可用合计 135。\nB3 · 仓库垛位：系统可用 135。\n"
                "- 00-1-01-01-1（SYN） 区域 01 垛位 01-1：现存 84，系统可用 80，可装箱 80。\n"
                "- 00-1-01-03-1（SYN）：现存 60，系统可用 55。",
                false);
            Advance(180);
            assert(!label("1. SYN3160A") && label("SYN3160B"));
            assert(label("1.") && label("00-1-01-01-1") && label("80"));
            assert(label("2.") && label("00-1-01-03-1") && label("55"));
            assert(label("Avail") && !label("84"));
            assert(!panel.pages() && !panel.TurnPage(1));
            if (!web) {
                auto* list = lv_obj_get_parent(lv_obj_get_parent(label("80")));
                assert(DragInventory(list, 48) == 0);
                Capture("result", i);
            }
            state.night = true;
            panel.Sync(state);
            theme();
            Advance(180);
            if (!web)
                Capture("nightstock", i);
            panel.Inventory(
                "SYN3160B · 仓库找货\n来源：GERP 测试，快照时间 2026-07-29T00:00:00+08:00。\n"
                "B3 · 仓库垛位：现存 8，系统可用 7。\n"
                "- 04-1-DD-02-A（SYN）：现存 8，系统可用 7。",
                false);
            assert(label("Qty") && label("8") && !label("7") && !label("55"));
            Advance(30100);
            panel.Tick();
            assert(!panel.inventory_visible() && panel.showing_clock());
            state.night = false;
            panel.Sync(state);
            theme();
            panel.Inventory(
                "1. MODEL-1\n2. MODEL-2\n3. MODEL-3\n4. MODEL-4\n5. MODEL-5\n"
                "6. MODEL-6\n7. MODEL-7\n8. MODEL-8\n9. MODEL-9\n10. MODEL-10",
                true);
            assert(!panel.pages() && !panel.TurnPage(1));
            theme();
            Advance(75000);
            panel.Tick();
            assert(label("1. MODEL-1") && !label("10. MODEL-10"));
            if (!web) {
                auto* list = lv_obj_get_parent(lv_obj_get_parent(label("1. MODEL-1")));
                Tap(width - 20, height / 2);
                assert(last == A::Count && !lv_obj_get_scroll_y(list));
                auto offset = DragInventory(list, 47);
                assert(offset > 0 && offset < 50);
                Advance(6500);
                panel.Tick();
                assert(lv_obj_get_scroll_y(list) == offset);
                for (int n = 0; n < 3; ++n)
                    DragInventory(list, 90);
                assert(label("10. MODEL-10"));
                Capture("moremodels", i);
            }
            Advance(15100);
            panel.Tick();
            assert(!panel.inventory_visible());
            std::string many =
                "SYN3160B-LONG-LONG-MODEL · 系统可用库存\n"
                "来源：GERP 测试，快照时间 2026-07-29T00:00:00+08:00。\n"
                "B3 · 仓库垛位：系统可用 135。";
            for (int n = 0; n < 12; ++n)
                many += "\n- 00-1-01-0" + std::to_string(n) + "-1（SYN）：现存 12，系统可用 10。";
            panel.Inventory(many.c_str(), false);
            theme();
            Advance(100);
            assert(label("1.") && !label("12.") && !panel.pages());
            if (!web) {
                auto* list = lv_obj_get_parent(lv_obj_get_parent(label("1.")));
                auto* column = label("Avail");
                assert(column && !lv_obj_get_scroll_y(list));
                const int top = lv_obj_get_y(column);
                Advance(24500);
                panel.Tick();
                auto offset = DragInventory(list, 53);
                assert(offset > 0 && offset < 60);
                state.night = true;
                panel.Sync(state);
                theme();
                Advance(7200);
                panel.Tick();
                assert(panel.inventory_visible() && lv_obj_get_scroll_y(list) == offset);
                assert(label("Avail") == column && lv_obj_get_y(column) == top);
                Capture("stockdrag", i);
                for (int n = 0; n < 7; ++n)
                    DragInventory(list, 75);
                assert(!lv_obj_get_scroll_bottom(list));
                assert(label("12.") && label("00-1-01-011-1") && label("10") && !label("1."));
                Capture("longstock", i);
                for (int n = 0; n < 7; ++n)
                    DragInventory(list, -75);
                assert(!lv_obj_get_scroll_y(list) && label("1.") && !label("12."));
                state.night = false;
                panel.Sync(state);
                theme();
                DragInventory(list, 48);
            }
            panel.Inventory("TEST-123", false);
            assert(label("TEST-123") && !label("12."));
            badge("revoked", 0xff5656);
            assert(!panel.inventory_visible());
            status.enabled = false;
            status.state = "off";
            panel.UpdateOffice(status);
            Advance(100);
            Tap(55, 22);
            assert(!panel.office_detail_visible());
            lv_obj_delete(wifi);
            printf("PASS %d by %d rotation %d\n", width, height, i * 90);
        }
    }
    lv_indev_delete(input);
    lv_display_delete(display);
    lv_deinit();
}
