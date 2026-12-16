#ifndef TEXT_CHAT_SERVER_H
#define TEXT_CHAT_SERVER_H

#include <esp_http_server.h>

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

    static esp_err_t IndexHandler(httpd_req_t* req);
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
    void StopCurrentAndReturnToIdle();
    void FinishStopCurrent();
    void PublishAudioState(const char* error = nullptr);
    void PublishDisplayState(bool saved = false, const char* error = nullptr);
    void PublishMicrophoneState(const char* error = nullptr);
    void PublishWakeWordState(const char* error = nullptr);
    void PublishStopState(const char* message = nullptr);

    std::mutex lifecycle_mutex_;
    std::mutex broadcast_mutex_;
    httpd_handle_t server_handle_ = nullptr;
    RobotLcdDisplay* display_ = nullptr;
    int unmuted_volume_ = 70;
    std::atomic<bool> stop_in_progress_{false};
};

#endif  // TEXT_CHAT_SERVER_H
