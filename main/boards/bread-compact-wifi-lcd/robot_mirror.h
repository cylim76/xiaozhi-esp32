#pragma once

#include <lvgl.h>

#include <cstdint>
#include <cstdlib>
#include <memory>

// Board-local, RGB565 partial rendering only. All calls except compressing and sending the returned
// packet run under the LVGL lock. A second pointer leaves the physical I2C input intact.
class RobotMirror {
public:
    enum class View { Main, Drawer, Network, Sleep, Reminder, Office, Private };
    using ReadView = View (*)(void*);
    enum class Result { Frame, Pending, Unchanged, Blocked, Stale, Busy, Unsupported };
    static bool IsVirtualPointer(lv_indev_t* input) {
        return input && lv_indev_get_read_cb(input) == Read;
    }
    static constexpr size_t kPixels = 240 * 320;

    // Little endian on the S3. Format 0 = RGB565, 1 = (count, RGB565), 2 = asleep.
    struct Header {
        uint8_t magic[2], version, format;
        uint16_t width, height;
        uint32_t sequence, layout;
    };
    static_assert(sizeof(Header) == 16);
    struct Packet {
        std::unique_ptr<void, decltype(&std::free)> data{nullptr, &std::free};
        size_t size = 0;
        void Compress();
    };

    void Attach(lv_display_t* display, ReadView read, void* context);
    ~RobotMirror();
    Result Poll(uint32_t previous, Packet& packet);
    Result Tap(uint32_t layout, uint32_t x, uint32_t y);
    bool CanTouch(uint32_t layout, uint32_t x, uint32_t y) const;

private:
    static void Flush(lv_event_t* e);
    static void Read(lv_indev_t* input, lv_indev_data_t* data);
    void Capture(const lv_area_t& area);
    void Reset();
    bool Current() const;

    lv_display_t* display_ = nullptr;
    lv_indev_t* input_ = nullptr;
    lv_timer_t* expiry_ = nullptr;
    ReadView read_ = nullptr;
    void* context_ = nullptr;
    View view_ = View::Private;
    lv_display_rotation_t rotation_{};
    uint16_t* pixels_ = nullptr;
    uint16_t width_ = 0, height_ = 0;
    uint32_t sequence_ = 0, layout_ = 0, last_poll_ = 0;
    lv_point_t point_{};
    bool active_ = false, ready_ = false, dirty_ = false, pending_ = false;
};
