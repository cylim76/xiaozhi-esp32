#ifndef LIGHT_GATEWAY_CONTROLLER_H
#define LIGHT_GATEWAY_CONTROLLER_H

#include <freertos/FreeRTOS.h>
#include <freertos/queue.h>
#include <cstdint>
#include <expected>
#include <mutex>
#include <string>

class LightGatewayController {
public:
    static LightGatewayController& GetInstance();

    void RegisterTools();
    std::string OpenConfigAuthorization();
    bool AuthorizeConfigUpdate(const std::string& code);
    std::string GetPublicConfigJson();
    std::expected<void, std::string> UpdateConfig(const std::string& base_url,
                                                  const std::string& token,
                                                  bool clear_token);
    std::expected<std::string, std::string> GetStatus();

private:
    LightGatewayController();
    LightGatewayController(const LightGatewayController&) = delete;
    LightGatewayController& operator=(const LightGatewayController&) = delete;

    struct Endpoint {
        std::string url;
        std::string token;
    };

    Endpoint GetEndpoint();
    std::expected<std::string, std::string> Request(const Endpoint& endpoint,
                                                    const std::string& method,
                                                    const std::string& path, std::string body = {},
                                                    int timeout_ms = 5000, int connection_id = 3);
    std::expected<std::string, std::string> Control(const std::string& target,
                                                   const std::string& action);
    std::expected<std::string, std::string> GetCommandResult(const Endpoint& endpoint,
                                                             int command_id, int timeout_ms);
    static void RunWorker(void* queue);

    static bool IsValidBaseUrl(const std::string& value);
    static bool IsValidToken(const std::string& value);

    std::mutex mutex_;
    std::string base_url_;
    std::string token_;
    std::string config_code_;
    int64_t config_expires_us_ = 0;
    int config_attempts_left_ = 0;
    int64_t last_control_us_ = 0;
    QueueHandle_t work_queue_ = nullptr;
    bool tools_registered_ = false;
};

#endif  // LIGHT_GATEWAY_CONTROLLER_H
