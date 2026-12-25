#include "office_usb.h"
#include "sdkconfig.h"

#if CONFIG_ROBOT_OFFICE_USB

#include "application.h"
#include "board.h"
#include "display.h"
#include "office_usb_protocol.h"

#include <driver/usb_serial_jtag.h>
#include <esp_log.h>
#include <esp_timer.h>
#include <freertos/FreeRTOS.h>
#include <freertos/queue.h>
#include <freertos/task.h>
#include <mbedtls/base64.h>
#include <nvs.h>

#include <algorithm>
#include <array>
#include <atomic>

namespace office_usb {
namespace {

constexpr const char* kTag = "OfficeUsb";
constexpr const char* kSettings = "robot_mode";
constexpr const char* kOfficeKey = "office";
constexpr int64_t kBridgeTimeoutUs = 4000000;
constexpr int64_t kAckTimeoutUs = 3000000;
constexpr uint64_t kSessionMask = 0xffffffff00000000ULL;
std::atomic<bool> running{false};
constexpr uint32_t kMaxChunks = 600;
constexpr size_t kSamplesPerChunk = 320;
struct AudioChunk {
    uint32_t generation;
    std::array<int16_t, kSamplesPerChunk> samples;
};
QueueHandle_t audio_queue = nullptr;
std::atomic<uint32_t> capture_generation{0};
std::atomic<bool> overflow{false};
std::atomic<bool> toggle_requested{false};

bool LoadOfficeMode() {
    nvs_handle_t handle;
    auto error = nvs_open(kSettings, NVS_READONLY, &handle);
    uint8_t office = 0;
    if (error == ESP_OK) {
        error = nvs_get_u8(handle, kOfficeKey, &office);
        nvs_close(handle);
    }
    if (error == ESP_ERR_NVS_NOT_FOUND) {
        return false;
    }
    if (error != ESP_OK) {
        ESP_LOGE(kTag, "Reading robot mode failed: %s", esp_err_to_name(error));
        return true;
    }
    return office != 0;
}

void Notify(const char* message) {
    Application::GetInstance().Schedule([message] {
        Board::GetInstance().GetDisplay()->ShowNotification(message, 3500);
    });
}

bool Send(const char* type, uint64_t id, const char* payload = "{}") {
    // Only the USB worker writes frames. Keep large buffers off its stack.
    static char buffer[kMaxOutputLine + 1];
    const auto line = EncodeFrame(buffer, type, id, payload);
    return !line.empty() &&
           usb_serial_jtag_write_bytes(line.data(), line.size(), pdMS_TO_TICKS(50)) ==
               static_cast<int>(line.size());
}

void CaptureSamples(std::span<const int16_t> pcm) {
    const auto generation = capture_generation.load();
    if (generation == 0) {
        return;
    }
    if (pcm.size() != kSamplesPerChunk) {
        overflow = true;
        return;
    }
    AudioChunk chunk{generation, {}};
    std::copy(pcm.begin(), pcm.end(), chunk.samples.begin());
    if (xQueueSend(audio_queue, &chunk, 0) != pdTRUE) {
        overflow = true;
    }
}

bool SendAudio(uint64_t id, uint32_t index, const AudioChunk& chunk) {
    constexpr size_t kPcmBytes = kSamplesPerChunk * sizeof(int16_t);
    static unsigned char base64[(kPcmBytes + 2) / 3 * 4 + 1];
    size_t size = 0;
    if (mbedtls_base64_encode(base64, sizeof(base64), &size,
                             reinterpret_cast<const unsigned char*>(chunk.samples.data()),
                             kPcmBytes) != 0) {
        return false;
    }
    static char payload[sizeof(base64) + 45];
    std::snprintf(payload, sizeof(payload), "{\"index\":%lu,\"pcm\":\"%.*s\"}",
                  static_cast<unsigned long>(index), static_cast<int>(size),
                  reinterpret_cast<const char*>(base64));
    return Send("audio", id, payload);
}

void Run(void*) {
    auto& audio = Application::GetInstance().GetAudioService();
    FrameReader reader;
    uint64_t session = 0;
    uint64_t active_id = 0;
    uint32_t sequence = 0;
    uint32_t chunks = 0;
    int64_t last_hello = 0;
    int64_t started_at = 0;
    bool capturing = false;
    uint8_t bytes[64]{};

    const auto stop_capture = [&] {
        audio.EnableLocalCapture(false);
        capture_generation = 0;
        xQueueReset(audio_queue);
        capturing = false;
        active_id = 0;
    };

    for (;;) {
        const auto count = usb_serial_jtag_read_bytes(
            bytes, sizeof(bytes), pdMS_TO_TICKS(capturing ? 10 : 50));
        const auto now = esp_timer_get_time();
        for (int i = 0; i < count; ++i) {
            Frame frame{};
            if (!reader.Read(bytes[i], frame)) {
                continue;
            }
            if (frame.type == "hello" && (frame.id & kSessionMask) == frame.id) {
                if (session != frame.id) {
                    if (active_id != 0) {
                        stop_capture();
                        Notify("Bridge 已重连，请重新录音");
                    }
                    session = frame.id;
                    sequence = 0;
                }
                last_hello = now;
                Send("ready", session);
            } else if (active_id != 0 && frame.id == active_id && !capturing) {
                if (frame.type == "accepted") {
                    xQueueReset(audio_queue);
                    overflow = false;
                    capture_generation = sequence;
                    audio.EnableLocalCapture(true);
                    capturing = true;
                    started_at = now;
                    chunks = 0;
                    Notify("正在录音，再按 BOOT 结束");
                } else if (frame.type == "busy") {
                    stop_capture();
                    Notify("电脑正在处理，请稍后再录音");
                }
            }
        }

        const bool linked = session != 0 && now - last_hello < kBridgeTimeoutUs;
        if (active_id != 0 && (!linked || (!capturing && now - started_at >= kAckTimeoutUs))) {
            Send("cancel", active_id);
            stop_capture();
            Notify("未收到 Bridge 确认，请重试");
        }

        const bool toggled = toggle_requested.exchange(false);
        if (capturing) {
            // Keep the microphone task non-blocking. The bounded queue and serial timeout
            // cause the utterance to be dropped if the host cannot keep up.
            if (toggled || chunks >= kMaxChunks || now - started_at > 12000000) {
                audio.EnableLocalCapture(false);
                capture_generation = 0;
            }

            AudioChunk chunk;
            bool failed = overflow.load();
            while (!failed && chunks < kMaxChunks &&
                   xQueueReceive(audio_queue, &chunk, 0) == pdTRUE) {
                if (chunk.generation == sequence) {
                    failed = !SendAudio(active_id, chunks++, chunk);
                }
            }
            if (failed || overflow.load()) {
                Send("cancel", active_id);
                stop_capture();
                Notify("录音传输中断，请重试");
            } else if (capture_generation == 0 || chunks >= kMaxChunks) {
                char payload[32];
                std::snprintf(payload, sizeof(payload), "{\"chunks\":%lu}",
                              static_cast<unsigned long>(chunks));
                const bool sent = Send("record_end", active_id, payload);
                stop_capture();
                Notify(sent ? "录音已送到电脑，请核对文字" : "录音传输失败，请重试");
            }
            continue;
        }

        if (toggled && !linked) {
            Notify("请用 USB 连接电脑 Bridge");
        } else if (toggled && active_id == 0) {
            const uint64_t id = session | ++sequence;
            if (Send("record_start", id)) {
                started_at = now;
                active_id = id;
            } else {
                Notify("USB 发送失败，请重试");
            }
        }
    }
}

}  // namespace

bool IsOfficeMode() {
    static const bool enabled = LoadOfficeMode();
    return enabled;
}

void ToggleMode() {
    auto& app = Application::GetInstance();
    if (app.IsCriticalActionActive() || app.GetDeviceState() == kDeviceStateUpgrading) {
        Notify("设备正在更新，稍后再切换");
        return;
    }
    nvs_handle_t handle;
    auto error = nvs_open(kSettings, NVS_READWRITE, &handle);
    if (error == ESP_OK) {
        error = nvs_set_u8(handle, kOfficeKey, IsOfficeMode() ? 0 : 1);
        if (error == ESP_OK) {
            error = nvs_commit(handle);
        }
        nvs_close(handle);
    }
    if (error != ESP_OK) {
        Notify("保存模式失败，请重试");
        return;
    }
    Board::GetInstance().GetDisplay()->ShowNotification(
        IsOfficeMode() ? "切换到家庭 Wi-Fi，正在重启" : "切换到办公 USB，正在重启");
    capture_generation = 0;
    app.GetAudioService().EnableLocalCapture(false);
    app.Reboot();
}

void Start() {
    // The selected build routes logging to UART0 and reserves native USB for these frames.
    usb_serial_jtag_driver_config_t config = {.tx_buffer_size = 4096, .rx_buffer_size = 512};
    if (usb_serial_jtag_driver_install(&config) != ESP_OK) {
        Notify("办公 USB 启动失败");
        return;
    }
    audio_queue = xQueueCreate(8, sizeof(AudioChunk));
    if (!audio_queue || xTaskCreate(Run, "office_usb", 6144, nullptr, 3, nullptr) != pdPASS) {
        if (audio_queue) {
            vQueueDelete(audio_queue);
        }
        usb_serial_jtag_driver_uninstall();
        Notify("办公 USB 启动失败");
        return;
    }
    Application::GetInstance().GetAudioService().SetLocalCaptureSink(CaptureSamples);
    running = true;
}

void ToggleRecording() {
    if (running) {
        toggle_requested = true;
    } else {
        Notify("办公 USB 未就绪");
    }
}

}  // namespace office_usb

#endif
