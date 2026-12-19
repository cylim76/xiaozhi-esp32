// Native LVGL test. See docs/TESTING.md for the build commands.
#include "robot_cst836u.h"
#include "robot_panel.h"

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

void Tap(int x, int y) {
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

void Capture(const char* name, int angle) {
    if (!getenv("PANEL_SNAPSHOTS"))
        return;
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
}  // namespace

int main() {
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
    static uint8_t buffer[320 * 20 * 2];
    lv_display_set_buffers(display, buffer, nullptr, sizeof(buffer),
                           LV_DISPLAY_RENDER_MODE_PARTIAL);
    lv_display_set_flush_cb(
        display, [](lv_display_t* d, const lv_area_t*, uint8_t*) { lv_display_flush_ready(d); });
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
    lv_obj_set_style_bg_color(lv_screen_active(), lv_color_black(), 0);
    lv_obj_set_style_text_color(lv_screen_active(), lv_color_hex(0x91f6a6), 0);
    {
        RobotPanel panel;
        panel.Create(lv_screen_active(), &font_material_symbols_30_4,
                     [](A action) { last = action; });
        for (int i = 0; i < 4; ++i) {
            lv_display_set_rotation(display, static_cast<lv_display_rotation_t>(i));
            width = lv_display_get_horizontal_resolution(display);
            height = lv_display_get_vertical_resolution(display);
            panel.Layout(width, height);
            PanelState state;
            state.night = true;
            state.volume = 45;
            state.speaking = true;
            panel.Sync(state);
            panel.Message("abc\n123\n456\n789\nabc\ndef\nxyz");
            assert(panel.pages() == 3 && panel.page() == 1);
            Advance(200);
            Capture("face", i);
            Tap(width - 16, height - 40);
            assert(last == A::Next);
            assert(panel.TurnPage(1));
            Tap(16, height - 40);
            assert(last == A::Previous);
            assert(panel.TurnPage(-1));
            assert(!panel.TurnPage(-1));
            Advance(4600);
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
            panel.Layout(width, height);
            assert(panel.page() == 2);
            int left = std::max(0, width - 248);
            int row = (height - 68) / 3;
            int step = (width - left - 34) / 4 + 6;
            for (auto [action, x, y] : {std::tuple{A::Microphone, left + step + 32, 48 + row / 2},
                                        {A::Speaker, left + 2 * step + 32, 48 + row / 2},
                                        {A::Night, width - 32, 48 + row / 2},
                                        {A::VolumeDown, left + 32, 54 + row + row / 2},
                                        {A::VolumeUp, width - 32, 54 + row + row / 2},
                                        {A::Dim, left + 32, height - 30},
                                        {A::Brighten, width - 32, height - 30},
                                        {A::Sleep, width - 66, 20},
                                        {A::Network, width - 110, 20},
                                        {A::Stop, left + 32, 48 + row / 2}}) {
                Tap(x, y);
                assert(last == action);
            }
            Advance(250);
            Tap(width - 20, 20);
            Advance(11000);
            Advance(300);
            Tap(width - 32, height - 30);
            assert(last != A::Brighten);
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
            state.muted_mic = true;
            panel.Sync(state);
            Advance(1000);
            Tap(width / 2, height / 2);
            Tap(width / 2, height / 2);
            assert(last == A::Count);
            printf("PASS %d by %d rotation %d\n", width, height, i * 90);
        }
    }
    lv_indev_delete(input);
    lv_display_delete(display);
    lv_deinit();
}
