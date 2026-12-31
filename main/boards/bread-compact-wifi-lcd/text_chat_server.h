#ifndef TEXT_CHAT_SERVER_H
#define TEXT_CHAT_SERVER_H

#include <esp_http_server.h>
#include "robot_panel.h"

#include <atomic>
#include <cstdint>
#include <mutex>
#include <string>

class RobotLcdDisplay;

class TextChatServer {
public:
    static TextChatServer& GetInstance();

    void SetDisplay(RobotLcdDisplay* display) { display_ = display; }
    bool Start(uint16_t port = 80);
    bool Stop();
    void PublishMessage(const char* role, const std::string& text, const char* event = nullptr);
    void HandleControl(PanelAction action, int value = -1);
    void RefreshControls();
#ifdef CONFIG_ROBOT_CONTROL_BUTTONS
    void HandleVolumeButton(int step);
    void HandleSpeakerMuteButton();
    void HandleMicMuteButton();
    void HandleStopButton();
#endif

private:
    TextChatServer() = default;
    ~TextChatServer() = default;
    TextChatServer(const TextChatServer&) = delete;
    TextChatServer& operator=(const TextChatServer&) = delete;

    static esp_err_t InventoryConfigHandler(httpd_req_t* req);
    static esp_err_t IndexHandler(httpd_req_t* req);
    static esp_err_t ScreenHandler(httpd_req_t* req);
    static esp_err_t WakePinyinHandler(httpd_req_t* req);
    static esp_err_t WebSocketHandler(httpd_req_t* req);
    static esp_err_t GatewayConfigGetHandler(httpd_req_t* req);
    static esp_err_t GatewayConfigPostHandler(httpd_req_t* req);
    static esp_err_t GatewayStatusHandler(httpd_req_t* req);
    static void BroadcastJob(void* arg);
    void QueueBroadcast(char* json);

    void SetMuted(bool muted);
    void SetVolume(int volume);
    void SetDisplayRotation(int degrees);
    void SetMicrophoneStandby(bool standby);
    void StopCurrentAndReturnToIdle(bool restore_mic = false);
    void FinishStopCurrent();
    void PublishAudioState(const char* error = nullptr);
    void PublishDisplayState(bool saved = false, const char* error = nullptr,
                             bool panel_only = false);
    void PublishMicrophoneState(const char* error = nullptr);
    void PublishWakeWordState(const char* error = nullptr);
    void PublishStopState(const char* message = nullptr);

    std::mutex lifecycle_mutex_;
    std::mutex broadcast_mutex_;
    httpd_handle_t server_handle_ = nullptr;
    RobotLcdDisplay* display_ = nullptr;
    PanelState last_panel_;
    std::string web_qr_;
    int unmuted_volume_ = 70;
    std::atomic<bool> stop_in_progress_{false};
};

#endif  // TEXT_CHAT_SERVER_H
