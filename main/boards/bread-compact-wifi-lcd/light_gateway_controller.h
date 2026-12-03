#ifndef LIGHT_GATEWAY_CONTROLLER_H
#define LIGHT_GATEWAY_CONTROLLER_H

#include <expected>
#include <mutex>
#include <string>

class LightGatewayController {
public:
    static LightGatewayController& GetInstance();

    void RegisterTools();
    std::string GetPublicConfigJson();
    std::expected<void, std::string> UpdateConfig(const std::string& base_url,
                                                  const std::string& token,
                                                  bool clear_token);
    std::expected<std::string, std::string> GetStatus();

private:
    LightGatewayController();
    LightGatewayController(const LightGatewayController&) = delete;
    LightGatewayController& operator=(const LightGatewayController&) = delete;

    std::expected<std::string, std::string> Request(const std::string& method,
                                                   const std::string& path,
                                                   std::string body = {});
    std::expected<std::string, std::string> Control(const std::string& target,
                                                   const std::string& action);
    std::expected<std::string, std::string> GetCommandResult(int command_id);

    static bool IsValidBaseUrl(const std::string& value);
    static bool IsValidToken(const std::string& value);

    std::mutex mutex_;
    std::string base_url_;
    std::string token_;
    bool tools_registered_ = false;
};

#endif  // LIGHT_GATEWAY_CONTROLLER_H
