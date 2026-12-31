#include "robot_panel.h"

#include <algorithm>
#include <cstdio>

namespace {
// Use simple vector strokes instead of a second large font or icon atlas.
struct Canvas {
    lv_layer_t* layer;
    int left, top;
    lv_color_t ink, accent, bg;
    bool night;

    void Line(int x, int y, int xx, int yy, int size, lv_color_t color) const {
        lv_draw_line_dsc_t d;
        lv_draw_line_dsc_init(&d);
        d.p1.x = left + x;
        d.p1.y = top + y;
        d.p2.x = left + xx;
        d.p2.y = top + yy;
        d.width = size;
        d.color = color;
        d.round_start = d.round_end = size < 5;
        lv_draw_line(layer, &d);
    }
    void Circle(int x, int y, int r, lv_color_t color) const {
        lv_area_t area{left + x - r, top + y - r, left + x + r, top + y + r};
        lv_draw_rect_dsc_t d;
        lv_draw_rect_dsc_init(&d);
        d.radius = LV_RADIUS_CIRCLE;
        d.bg_color = color;
        lv_draw_rect(layer, &d, &area);
    }
    void Label(int x, int y, const char* text, const lv_font_t* font, int width) const {
        lv_draw_label_dsc_t d;
        lv_draw_label_dsc_init(&d);
        d.text = text;
        d.text_local = 1;
        d.font = font;
        d.align = LV_TEXT_ALIGN_CENTER;
        d.color = ink;
        int row = lv_font_get_line_height(font);
        lv_area_t area{left + x - width / 2, top + y - row / 2, left + x + (width - 1) / 2,
                       top + y + (row - 1) / 2};
        lv_draw_label(layer, &d, &area);
    }
    void Weather(int x, int y, const Sky& sky, int scale) const {
        if (sky.code < 0) {
            Label(x, y, "--", LV_FONT_DEFAULT, 36);
            return;
        }
        auto color = night ? ink : lv_color_hex(sky.day ? 0xffbd42 : 0xb0c9ff);
        auto stroke = [&](int a, int b, int c, int d) {
            Line(x + a * scale, y + b * scale, x + c * scale, y + d * scale, scale + 1, color);
        };
        const int code = sky.code;
        if (code <= 2) {
            const int cx = x - (code > 0 ? 4 * scale : 0), cy = y - (code > 0 ? 3 * scale : 0);
            Circle(cx, cy, sky.day ? 5 * scale : 8 * scale, color);
            if (!sky.day) {
                Circle(cx + 3 * scale, cy - 3 * scale, 7 * scale, bg);
            } else {
                Circle(cx, cy, 3 * scale, bg);
                for (int sign : {-1, 1}) {
                    Line(cx + sign * 7 * scale, cy, cx + sign * 10 * scale, cy, scale + 1, color);
                    Line(cx, cy + sign * 7 * scale, cx, cy + sign * 10 * scale, scale + 1, color);
                    for (int k : {-1, 1})
                        Line(cx + sign * 5 * scale, cy + k * 5 * scale, cx + sign * 7 * scale,
                             cy + k * 7 * scale, scale + 1, color);
                }
            }
            if (!code)
                return;
        }
        color = night ? ink : lv_color_hex(code >= 51 ? 0x90b5da : 0xc6dbef);
        const int base = y + (code <= 2 ? 4 : code > 3 ? -2 : 1) * scale;
        Circle(x - 5 * scale, base, 4 * scale, color);
        Circle(x + 4 * scale, base, 5 * scale, color);
        Circle(x, base - 3 * scale, 5 * scale, color);
        Line(x - 5 * scale, base + scale, x + 4 * scale, base + scale, 6 * scale, color);
        color = night ? ink : lv_color_hex(code >= 95 ? 0xffc652 : 0x49b7ff);
        if (code >= 95) {
            stroke(1, 1, -2, 6);
            stroke(-2, 6, 2, 6);
            stroke(2, 6, -1, 10);
        } else if (code == 45 || code == 48) {
            stroke(-6, 6, 6, 6);
            stroke(-3, 9, 4, 9);
        } else if (code >= 51) {
            for (int i : {-5, 0, 5}) {
                if ((code >= 71 && code <= 77) || code == 85 || code == 86)
                    Circle(x + i * scale, y + 7 * scale, scale, color);
                else
                    stroke(i, 6, i - 1, 9);
            }
        }
    }
    void Time(int x, int y, int w, int h, int hour, int minute) const {
        constexpr unsigned digits[] = {0x3f, 0x06, 0x5b, 0x4f, 0x66, 0x6d, 0x7d, 0x07, 0x7f, 0x6f};
        const int values[] = {hour / 10, hour % 10, minute / 10, minute % 10};
        int thick = std::max(5, h / 10);
        const int gap = 7, colon = 18, dw = (w - 2 * gap - colon) / 4;
        const int topY = y + thick / 2, mid = y + h / 2, bottom = y + h - 1 - thick / 2;
        for (int i = 0; i < 4; ++i) {
            const auto mask = hour < 0 ? 0x40 : digits[values[i]];
            const int a = x + i * (dw + gap) + (i >= 2 ? colon - gap : 0) + thick / 2,
                      b = a + dw - thick;
            if (mask & 1)
                Line(a + 1, topY, b - 1, topY, thick, ink);
            if (mask & 2)
                Line(b, topY + 2, b, mid - 2, thick, ink);
            if (mask & 4)
                Line(b, mid + 2, b, bottom - 2, thick, ink);
            if (mask & 8)
                Line(a + 1, bottom, b - 1, bottom, thick, ink);
            if (mask & 16)
                Line(a, mid + 2, a, bottom - 2, thick, ink);
            if (mask & 32)
                Line(a, topY + 2, a, mid - 2, thick, ink);
            if (mask & 64)
                Line(a + 1, mid, b - 1, mid, thick, ink);
        }
        Circle(x + w / 2, y + h / 3, thick / 2, ink);
        Circle(x + w / 2, y + 2 * h / 3, thick / 2, ink);
    }
};
}  // namespace

void RobotPanel::DrawClock(lv_layer_t* layer) {
    lv_area_t area;
    lv_obj_get_coords(face_, &area);
    const int w = lv_area_get_width(&area), h = lv_area_get_height(&area);
    const bool wide = width_ > height_;
    const bool night = state_.night;
    const auto colors = palette();
    Canvas c{layer,
             area.x1,
             area.y1,
             lv_color_hex(colors.text),
             lv_color_hex(night ? 0x224333 : 0x384d64),
             lv_color_hex(colors.bg),
             night};
    const int split = h - lv_obj_get_height(forecast_);
    const int reserve = wide ? std::max(94, w / 3) : 0;
    const int xWeather = w - reserve / 2;
    int digitWidth = w - reserve - 24;
    int digitHeight = std::min(split - (wide ? 15 : 64), digitWidth * 2 / 5);
    c.Time(12, (split - (wide ? 0 : 55) - digitHeight) / 2, digitWidth, digitHeight, clock_.hour,
           clock_.minute);
    char text[24];
    if (clock_.now.code >= 0)
        std::snprintf(text, sizeof(text), "%d°C", clock_.now.temp);
    else
        std::snprintf(text, sizeof(text), "--");
    if (wide) {
        c.Line(w - reserve, 7, w - reserve, split - 9, 1, c.accent);
        c.Weather(xWeather, split / 2 - 14, clock_.now, 2);
        c.Label(xWeather, split - 19, text, font_, reserve - 4);
    } else {
        c.Weather(w / 2 - 42, split - 28, clock_.now, 2);
        c.Label(w / 2 + 30, split - 28, text, font_, 96);
    }
    c.Line(8, split, w - 9, split, 1, c.accent);
}

void RobotPanel::DrawHour(lv_layer_t* layer, lv_obj_t* cell) {
    lv_area_t area;
    lv_obj_get_coords(cell, &area);
    const int w = lv_area_get_width(&area), h = lv_area_get_height(&area);
    const int index = lv_obj_get_index(cell);
    const auto& sky = clock_.hourly[index];
    const auto colors = palette();
    Canvas c{layer,       area.x1, area.y1, lv_color_hex(colors.text), {}, lv_color_hex(colors.bg),
             state_.night};
    char text[16];
    const int hour = clock_.HourAt(index);
    if (hour >= 0)
        std::snprintf(text, sizeof(text), "%02d:00", hour);
    else
        std::snprintf(text, sizeof(text), "--:--");
    c.Label(w / 2, 11, text, LV_FONT_DEFAULT, w);
    c.Weather(w / 2, h / 2 - 1, sky, 1);
    if (sky.code >= 0)
        std::snprintf(text, sizeof(text), "%d°", sky.temp);
    else
        std::snprintf(text, sizeof(text), "--");
    c.Label(w / 2, h - 15, text, LV_FONT_DEFAULT, w);
}
