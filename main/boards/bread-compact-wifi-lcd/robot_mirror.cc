#include "robot_mirror.h"

#include <cstring>

#ifdef ESP_PLATFORM
#include <esp_heap_caps.h>
#endif

namespace {
constexpr uint32_t kIdleMs = 2500;

void* Allocate(size_t bytes) {
#ifdef ESP_PLATFORM
    return heap_caps_malloc(bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
#else
    return std::malloc(bytes);
#endif
}
}  // namespace

void RobotMirror::Attach(lv_display_t* display, ReadView read, void* context) {
    if (!display || display_ || lv_display_get_color_format(display) != LV_COLOR_FORMAT_RGB565 ||
        lv_display_get_render_mode(display) != LV_DISPLAY_RENDER_MODE_PARTIAL)
        return;
    display_ = display;
    read_ = read;
    context_ = context;
    input_ = lv_indev_create();
    if (!input_)
        return;
    lv_indev_set_type(input_, LV_INDEV_TYPE_POINTER);
    lv_indev_set_display(input_, display);
    lv_indev_set_driver_data(input_, this);
    lv_indev_set_read_cb(input_, Read);
    lv_timer_pause(lv_indev_get_read_timer(input_));
    expiry_ = lv_timer_create(
        [](lv_timer_t* timer) {
            auto& self = *static_cast<RobotMirror*>(lv_timer_get_user_data(timer));
            if (lv_tick_elaps(self.last_poll_) >= kIdleMs)
                self.Reset();
        },
        500, this);
    if (expiry_) {
        lv_timer_pause(expiry_);
        lv_display_add_event_cb(display_, Flush, LV_EVENT_FLUSH_START, this);
    }
}

RobotMirror::~RobotMirror() {
    if (display_)
        lv_display_remove_event_cb_with_user_data(display_, Flush, this);
    if (expiry_)
        lv_timer_delete(expiry_);
    if (input_)
        lv_indev_delete(input_);
    std::free(pixels_);
}

void RobotMirror::Reset() {
    lv_timer_pause(expiry_);
    lv_timer_pause(lv_indev_get_read_timer(input_));
    active_ = ready_ = dirty_ = pending_ = false;
    std::free(pixels_);
    pixels_ = nullptr;
}

bool RobotMirror::Current() const {
    return active_ && rotation_ == lv_display_get_rotation(display_) && view_ == read_(context_) &&
           lv_tick_elaps(last_poll_) < kIdleMs;
}

void RobotMirror::Flush(lv_event_t* e) {
    auto& self = *static_cast<RobotMirror*>(lv_event_get_user_data(e));
    if (self.pixels_)
        self.Capture(*static_cast<const lv_area_t*>(lv_event_get_param(e)));
}

void RobotMirror::Capture(const lv_area_t& area) {
    // LV_EVENT_FLUSH_START runs before the SPI port swaps the two bytes of each pixel.
    auto* buf = lv_display_get_buf_active(display_);
    const size_t bytes = lv_area_get_width(&area) * sizeof(uint16_t);
    if (!Current() || !buf || !buf->data || area.x1 < 0 || area.y1 < 0 || area.x2 >= width_ ||
        area.y2 >= height_ || area.x2 < area.x1 || area.y2 < area.y1 ||
        buf->header.stride < bytes ||
        (area.y2 - area.y1) * buf->header.stride + bytes > buf->data_size) {
        Reset();
        return;
    }
    auto* src = buf->data;
    auto* dst = pixels_ + area.y1 * width_ + area.x1;
    for (int y = area.y1; y <= area.y2; ++y) {
        if (!ready_ || dirty_ || std::memcmp(dst, src, bytes) != 0) {
            std::memcpy(dst, src, bytes);
            dirty_ = true;
        }
        src += buf->header.stride;
        dst += width_;
    }
    if (lv_display_flush_is_last(display_) && dirty_) {
        ++sequence_;
        ready_ = true;
        dirty_ = false;
    }
}

RobotMirror::Result RobotMirror::Poll(uint32_t previous, Packet& packet) {
    if (!expiry_)
        return Result::Unsupported;
    if (!Current()) {
        Reset();
        view_ = read_(context_);
        if (view_ == View::Private)
            return Result::Blocked;
        rotation_ = lv_display_get_rotation(display_);
        width_ = lv_display_get_horizontal_resolution(display_);
        height_ = lv_display_get_vertical_resolution(display_);
        if (!((width_ == 240 && height_ == 320) || (width_ == 320 && height_ == 240)))
            return Result::Unsupported;
        if (view_ == View::Sleep) {
            ready_ = true;
            ++sequence_;
        } else {
            pixels_ = static_cast<uint16_t*>(Allocate(kPixels * sizeof(uint16_t)));
            if (!pixels_)
                return Result::Busy;
            std::memset(pixels_, 0, kPixels * sizeof(uint16_t));
            lv_obj_invalidate(lv_display_get_screen_active(display_));
        }
        ++layout_;
        active_ = true;
        lv_timer_resume(expiry_);
    }
    last_poll_ = lv_tick_get();
    if (!ready_)
        return Result::Pending;
    if (previous && previous == sequence_)
        return Result::Unchanged;

    packet.size = sizeof(Header) + (pixels_ ? kPixels * sizeof(uint16_t) : 0);
    packet.data.reset(Allocate(packet.size));
    if (!packet.data)
        return Result::Busy;
    auto* header = static_cast<Header*>(packet.data.get());
    *header = {{'X', 'Z'}, 1,      static_cast<uint8_t>(pixels_ ? 0 : 2), width_, height_,
               sequence_,  layout_};
    if (pixels_)
        std::memcpy(header + 1, pixels_, packet.size - sizeof(Header));
    return Result::Frame;
}

void RobotMirror::Packet::Compress() {
    // Compress outside the LVGL lock. Bound scratch space and keep raw RGB565 for busy scenes.
    if (size != sizeof(Header) + kPixels * sizeof(uint16_t))
        return;
    constexpr size_t kMaxRuns = 8192;
    const auto* header = static_cast<const Header*>(data.get());
    auto* src = reinterpret_cast<const uint16_t*>(header + 1);
    auto* packed = static_cast<Header*>(Allocate(sizeof(Header) + 4 * kMaxRuns));
    if (!packed)
        return;
    auto* out = reinterpret_cast<uint16_t*>(packed + 1);
    size_t pos = 0, runs = 0;
    while (pos < kPixels && runs < kMaxRuns) {
        size_t start = pos;
        uint16_t color = src[pos++];
        while (pos < kPixels && src[pos] == color && pos - start < UINT16_MAX)
            ++pos;
        *out++ = static_cast<uint16_t>(pos - start);
        *out++ = color;
        ++runs;
    }
    if (pos != kPixels) {
        std::free(packed);
        return;
    }
    *packed = *header;
    packed->format = 1;
    data.reset(packed);
    size = sizeof(Header) + runs * 4;
}

bool RobotMirror::CanTouch(uint32_t layout, uint32_t x, uint32_t y) const {
    return ready_ && Current() && layout == layout_ && x < width_ && y < height_ && !pending_;
}

RobotMirror::Result RobotMirror::Tap(uint32_t layout, uint32_t x, uint32_t y) {
    if (!CanTouch(layout, x, y))
        return Result::Stale;
    // LVGL rotates pointer reports from the native 240x320 panel into logical coordinates.
    const int px = x, py = y;
    switch (rotation_) {
        case LV_DISPLAY_ROTATION_0:
            point_ = {px, py};
            break;
        case LV_DISPLAY_ROTATION_90:
            point_ = {py, width_ - 1 - px};
            break;
        case LV_DISPLAY_ROTATION_180:
            point_ = {width_ - 1 - px, height_ - 1 - py};
            break;
        case LV_DISPLAY_ROTATION_270:
            point_ = {height_ - 1 - py, px};
            break;
    }
    pending_ = true;
    auto* timer = lv_indev_get_read_timer(input_);
    lv_timer_resume(timer);
    lv_timer_ready(timer);
    return Result::Unchanged;
}

void RobotMirror::Read(lv_indev_t* input, lv_indev_data_t* data) {
    auto& self = *static_cast<RobotMirror*>(lv_indev_get_driver_data(input));
    // Consume press and release in the same LVGL task turn, even if the browser disconnects.
    const bool press = self.pending_ && self.Current();
    self.pending_ = false;
    data->point = self.point_;
    data->state = press ? LV_INDEV_STATE_PRESSED : LV_INDEV_STATE_RELEASED;
    data->continue_reading = press;
    if (!press)
        lv_timer_pause(lv_indev_get_read_timer(input));
}
