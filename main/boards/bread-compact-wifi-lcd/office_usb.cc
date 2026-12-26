#include "office_usb.h"
#include "sdkconfig.h"

#if CONFIG_ROBOT_OFFICE_USB

#include "application.h"
#include "board.h"
#include "display.h"
#include "office_usb_protocol.h"
#include "office_inventory.h"

#include <driver/usb_serial_jtag.h>
#include <esp_heap_caps.h>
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
#include <cstdlib>
#include <cstring>
#include <memory>

namespace office_usb {
namespace {

constexpr const char* kTag = "OfficeUsb";
constexpr int64_t kBridgeTimeoutUs = 4000000;
constexpr int64_t kAckTimeoutUs = 3000000;
constexpr uint64_t kSessionMask = 0xffffffff00000000ULL;
std::atomic<bool> running{false};
std::atomic<bool> recording_busy{false};
std::atomic<bool> uploading{false};
std::atomic<bool> switching{false};
std::atomic<bool> configuring{false};
bool usb_available = false;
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
        return false;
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
    auto& app = Application::GetInstance();
    auto& audio = app.GetAudioService();
    FrameReader reader;
    uint64_t session = 0;
    uint64_t active_id = 0;
    uint32_t sequence = 0;
    uint32_t capture_id = 0;
    uint32_t chunks = 0;
    int64_t last_hello = 0;
    int64_t started_at = 0;
    bool capturing = false;
    constexpr size_t kChunkBytes = kSamplesPerChunk * sizeof(int16_t);
    std::unique_ptr<char, decltype(&free)> wifi_audio(nullptr, free);
    uint8_t bytes[64]{};

    const auto start_capture = [&](int64_t now) {
        xQueueReset(audio_queue);
        overflow = false;
        capture_generation = ++capture_id;
        audio.EnableLocalCapture(true);
        capturing = true;
        started_at = now;
        chunks = 0;
        Notify(wifi_audio ? "Wi-Fi 录音中，再按 BOOT 结束" : "USB 录音中，再按 BOOT 结束");
    };

    const auto finish = [&] {
        audio.EnableLocalCapture(false);
        capture_generation = 0;
        xQueueReset(audio_queue);
        capturing = false;
        active_id = 0;
        wifi_audio.reset();
        app.Schedule([&app] {
            app.EndLocalRecording();
            toggle_requested = false;
            uploading = false;
            recording_busy = false;
        });
    };

    for (;;) {
        const auto ticks = pdMS_TO_TICKS(capturing ? 10 : 50);
        int count = 0;
        if (usb_available) {
            count = usb_serial_jtag_read_bytes(bytes, sizeof(bytes), ticks);
        } else {
            vTaskDelay(ticks);
        }
        const auto now = esp_timer_get_time();
        if (switching) {
            if (active_id != 0) {
                Send("cancel", active_id);
            }
            if (capturing || active_id != 0) {
                finish();
            }
            continue;
        }
        for (int i = 0; i < count; ++i) {
            Frame frame{};
            if (!reader.Read(bytes[i], frame)) {
                continue;
            }
            if (frame.type == "hello" && (frame.id & kSessionMask) == frame.id) {
                if (session != frame.id) {
                    if (active_id != 0) {
                        finish();
                        Notify("Bridge 已重连，请重新录音");
                    }
                    session = frame.id;
                    sequence = 0;
                }
                last_hello = now;
                Send("ready", session);
            } else if (active_id != 0 && frame.id == active_id && !capturing) {
                if (frame.type == "accepted") {
                    start_capture(now);
                } else if (frame.type == "busy") {
                    finish();
                    Notify("电脑正在处理，请稍后再录音");
                }
            }
        }

        const bool linked = usb_available && usb_serial_jtag_is_connected() &&
                            session != 0 && now - last_hello < kBridgeTimeoutUs;
        if (active_id != 0 && (!linked || (!capturing && now - started_at >= kAckTimeoutUs))) {
            Send("cancel", active_id);
            finish();
            Notify("未收到 Bridge 确认，请重新录音");
        }

        const bool toggled = toggle_requested.exchange(false);
        if (capturing) {
            if (toggled || chunks >= kMaxChunks || now - started_at > 12000000) {
                audio.EnableLocalCapture(false);
                capture_generation = 0;
            }

            AudioChunk chunk;
            bool failed = overflow.load();
            while (!failed && chunks < kMaxChunks &&
                   xQueueReceive(audio_queue, &chunk, 0) == pdTRUE) {
                if (chunk.generation != capture_id) {
                    continue;
                }
                if (wifi_audio) {
                    std::memcpy(wifi_audio.get() + chunks * kChunkBytes,
                                chunk.samples.data(), kChunkBytes);
                } else {
                    failed = !SendAudio(active_id, chunks, chunk);
                }
                ++chunks;
            }
            if (failed || overflow.load()) {
                if (active_id != 0) {
                    Send("cancel", active_id);
                }
                finish();
                Notify("录音传输中断，请重试");
            } else if (capture_generation == 0 || chunks >= kMaxChunks) {
                if (wifi_audio) {
                    uploading = true;
                    Notify("正在通过 Wi-Fi 查询库存");
                    const auto generation = audio.PlaybackGeneration();
                    if (!switching) {
                        const auto result = office_inventory::Query({wifi_audio.get(), chunks * kChunkBytes});
                        wifi_audio.reset();
                        app.Schedule([text = result.text, failed = result.failed] {
                            auto* display = Board::GetInstance().GetDisplay();
                            display->ShowNotification(failed ? "办公查询失败" : "Wi-Fi 库存查询已返回");
                            display->SetChatMessage("office_inventory", text.c_str());
                        });
                        office_inventory::PlayAnswer(result.speech_id, generation, result.speech_parts);
                    }
                    finish();
                } else {
                    char payload[32];
                    std::snprintf(payload, sizeof(payload), "{\"chunks\":%lu}",
                                  static_cast<unsigned long>(chunks));
                    const bool sent = Send("record_end", active_id, payload);
                    finish();
                    Notify(sent ? "录音已送到电脑，请核对文字" : "录音传输失败，请重试");
                }
            }
            continue;
        }

        if (!toggled || active_id != 0) {
            continue;
        }
        const auto route = SelectRoute(EnterpriseEnabled(), linked, !linked && office_inventory::CanQuery());
        if (route == RecordingRoute::Usb) {
            const uint64_t id = session | ++sequence;
            if (Send("record_start", id)) {
                started_at = now;
                active_id = id;
            } else {
                finish();
                Notify("USB 发送失败，请重试");
            }
        } else if (route == RecordingRoute::Wifi) {
            wifi_audio.reset(static_cast<char*>(
                heap_caps_malloc(kMaxChunks * kChunkBytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)));
            if (wifi_audio) {
                start_capture(now);
            } else {
                finish();
                Notify("内存不足，无法开始 Wi-Fi 录音");
            }
        } else {
            finish();
            Notify(office_inventory::HasAddress() ? "无法连接办公服务器，请检查公司网络"
                                                  : "请连接 Bridge 或在办公助手填写 API 地址");
        }
    }
}

}  // namespace

bool IsOfficeMode() {
    static const bool enabled = LoadOfficeMode();
    return enabled;
}

bool EnterpriseEnabled() {
    return IsOfficeMode() && !switching;
}

bool RecordingBusy() {
    return recording_busy;
}

bool BeginSettings() {
    if (configuring.exchange(true))
        return false;
    auto& app = Application::GetInstance();
    if (switching || recording_busy || app.IsCriticalActionActive() ||
        app.GetDeviceState() != kDeviceStateIdle) {
        configuring = false;
        return false;
    }
    return true;
}

void EndSettings(bool restart) {
    if (!restart) {
        configuring = false;
        return;
    }
    // Mode is latched at boot. Reply to the phone before stopping the network.
    switching = true;
    Application::GetInstance().Schedule([] {
        Board::GetInstance().GetDisplay()->ShowNotification(
            IsOfficeMode() ? "切换到家庭模式，正在重启" : "切换到办公模式，正在重启");
        Application::GetInstance().Reboot();
    });
}

void Start() {
    // The selected build routes logging to UART0 and reserves native USB for these frames.
    usb_serial_jtag_driver_config_t config = {.tx_buffer_size = 4096, .rx_buffer_size = 512};
    usb_available = usb_serial_jtag_driver_install(&config) == ESP_OK;
    audio_queue = xQueueCreate(8, sizeof(AudioChunk));
    if (!audio_queue || xTaskCreate(Run, "office_usb", 6144, nullptr, 3, nullptr) != pdPASS) {
        if (audio_queue) {
            vQueueDelete(audio_queue);
        }
        if (usb_available) {
            usb_serial_jtag_driver_uninstall();
        }
        Notify("办公录音启动失败");
        return;
    }
    Application::GetInstance().GetAudioService().SetLocalCaptureSink(CaptureSamples);
    running = true;
}

void ToggleRecording() {
    if (!EnterpriseEnabled() || !running) {
        Notify("办公库存未就绪");
        return;
    }
    if (uploading) {
        Notify("正在查询库存，请稍等");
        return;
    }
    if (!recording_busy.exchange(true)) {
        if (configuring || !Application::GetInstance().BeginLocalRecording()) {
            recording_busy = false;
            Notify("请先完成设置或结束对话，并确认麦克风已开启");
            return;
        }
    }
    toggle_requested = true;
}

}  // namespace office_usb

#endif
