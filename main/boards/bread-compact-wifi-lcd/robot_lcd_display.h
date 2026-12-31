#ifndef ROBOT_LCD_DISPLAY_H
#define ROBOT_LCD_DISPLAY_H

#include "display/lcd_display.h"
#include "robot_mirror.h"
#include "robot_panel.h"

#include <esp_err.h>

class RobotLcdDisplay : public SpiLcdDisplay {
public:
    using SpiLcdDisplay::SpiLcdDisplay;

    static bool IsRotationAngle(int degrees);
    bool SupportsRotation() const;
    int rotation_degrees() const { return rotation_degrees_; }
    void RestoreRotation();
    esp_err_t SaveRotation(int degrees);
    void SetupUI() override;
    void SetTheme(Theme* theme) override;
    bool SetUserTheme(Theme* theme) override;
    void SetPreviewImage(std::unique_ptr<LvglImage> image) override;
    void SetChatMessage(const char* role, const char* content) override;
    void RemoveChatMessage(const char* role, const char* content) override;
    void ClearChatMessages() override;
    void SetHideSubtitle(bool hide) override;
    bool SetEmotion(const char* emotion) override;
    void UpdateStatusBar(bool update_all = false) override;
    void ShowWifiProvisioning(const std::string& ssid, const std::string& url) override;
    bool HasPanel() const { return panel_.ready(); }
    const PanelState& controls() const { return controls_; }
    void RefreshControls();
    bool ShowOfficeCode(const std::string& digits, int64_t deadline);
    RobotMirror::Result ScreenRequest(const uint32_t* request, size_t words,
                                      RobotMirror::Packet& packet);
    const char* ApplyControl(PanelAction action, int value);
    const char* touch_name() const { return touch_name_; }

private:
    void ApplyRotation(int degrees);
    int rotation_degrees_ = 0;
    void LayoutPanel();
    void ApplyPanelColors(bool force = false);
    uint32_t panel_background_ = UINT32_MAX;
    void SetNight(bool night);
    void SetSleep(bool sleep);
    void SetAutomatic(bool enabled);
    void SetHold(int32_t until);
    int32_t hold_until_ = 0;
    void InitTouch();
    const char* touch_name_ = "固件未启用触控";
    RobotPanel panel_;
    RobotMirror mirror_;
    int64_t inventory_until_ = 0;
    bool private_inventory_visible_ = false;
    PanelState controls_;
    int64_t settle_until_ = 0;
    bool check_fade_ = false;
    int64_t network_until_ = 0;
};

#endif  // ROBOT_LCD_DISPLAY_H
