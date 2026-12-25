#include "application.h"
#include "button.h"
#include "codecs/no_audio_codec.h"
#include "config.h"
#include "led/single_led.h"
#include "light_gateway_controller.h"
#include "home_inventory.h"
#include "mcp_server.h"
#include "office_usb.h"
#include "robot_clock_service.h"
#include "robot_lcd_display.h"
#include "settings.h"
#include "system_reset.h"
#include "text_chat_server.h"
#include "wifi_board.h"

#include <driver/i2c_master.h>
#include <driver/spi_common.h>
#include <esp_lcd_panel_io.h>
#include <esp_lcd_panel_ops.h>
#include <esp_lcd_panel_vendor.h>
#include <esp_log.h>
#include <lwip/inet.h>
#include <lwip/sockets.h>
#include <nvs.h>
#include <wifi_manager.h>

#include <array>

#if defined(LCD_TYPE_ILI9341_SERIAL)
#include "esp_lcd_ili9341.h"
#endif

#if defined(LCD_TYPE_GC9A01_SERIAL)
#include "esp_lcd_gc9a01.h"
static const gc9a01_lcd_init_cmd_t gc9107_lcd_init_cmds[] = {
    //  {cmd, { data }, data_size, delay_ms}
    {0xfe, (uint8_t[]){0x00}, 0, 0},
    {0xef, (uint8_t[]){0x00}, 0, 0},
    {0xb0, (uint8_t[]){0xc0}, 1, 0},
    {0xb1, (uint8_t[]){0x80}, 1, 0},
    {0xb2, (uint8_t[]){0x27}, 1, 0},
    {0xb3, (uint8_t[]){0x13}, 1, 0},
    {0xb6, (uint8_t[]){0x19}, 1, 0},
    {0xb7, (uint8_t[]){0x05}, 1, 0},
    {0xac, (uint8_t[]){0xc8}, 1, 0},
    {0xab, (uint8_t[]){0x0f}, 1, 0},
    {0x3a, (uint8_t[]){0x05}, 1, 0},
    {0xb4, (uint8_t[]){0x04}, 1, 0},
    {0xa8, (uint8_t[]){0x08}, 1, 0},
    {0xb8, (uint8_t[]){0x08}, 1, 0},
    {0xea, (uint8_t[]){0x02}, 1, 0},
    {0xe8, (uint8_t[]){0x2A}, 1, 0},
    {0xe9, (uint8_t[]){0x47}, 1, 0},
    {0xe7, (uint8_t[]){0x5f}, 1, 0},
    {0xc6, (uint8_t[]){0x21}, 1, 0},
    {0xc7, (uint8_t[]){0x15}, 1, 0},
    {0xf0,
    (uint8_t[]){0x1D, 0x38, 0x09, 0x4D, 0x92, 0x2F, 0x35, 0x52, 0x1E, 0x0C,
                0x04, 0x12, 0x14, 0x1f},
    14, 0},
    {0xf1,
    (uint8_t[]){0x16, 0x40, 0x1C, 0x54, 0xA9, 0x2D, 0x2E, 0x56, 0x10, 0x0D,
                0x0C, 0x1A, 0x14, 0x1E},
    14, 0},
    {0xf4, (uint8_t[]){0x00, 0x00, 0xFF}, 3, 0},
    {0xba, (uint8_t[]){0xFF, 0xFF}, 2, 0},
};
#endif
 
#define TAG "CompactWifiBoardLCD"

namespace {

constexpr char kDisplaySettingsNamespace[] = "display";
constexpr char kRotationKey[] = "rotation";

std::string QueryLocalIp(RobotLcdDisplay* display) {
    auto& wifi = WifiManager::GetInstance();
    if (wifi.IsConfigMode()) {
        return "正在配网，连上家庭 Wi-Fi 后再问我吧。";
    }
    if (!wifi.IsConnected()) {
        return "还没有连接 Wi-Fi，暂时没有局域网地址。";
    }

    const auto ip = wifi.GetIpAddress();
    in_addr address{};
    // lwIP also accepts shortened and hexadecimal addresses. Only read dotted decimal.
    char canonical[INET_ADDRSTRLEN];
    if (inet_pton(AF_INET, ip.c_str(), &address) != 1 || address.s_addr == INADDR_ANY ||
        address.s_addr == INADDR_BROADCAST ||
        !inet_ntop(AF_INET, &address, canonical, sizeof(canonical)) || ip != canonical) {
        return "还没有取得有效的局域网地址，请稍后再问。";
    }

    if (display && display->HasPanel()) {
        // MCP runs on the application task. Explicitly open (never toggle) the same
        // timed network page as the web UI, including wake and state broadcast.
        TextChatServer::GetInstance().HandleControl(PanelAction::Network, 1);
        if (display->controls().ip != ip) {
            return "网络地址正在变化，请稍后再问。";
        }
    }

    static constexpr const char* digits[] = {"零", "一", "二", "三", "四",
                                             "五", "六", "七", "八", "九"};
    std::string spoken;
    for (char c : ip) {
        spoken += c == '.' ? "，点，" : digits[c - '0'];
    }
    return "局域网 IPv4 为 " + ip + "。中文读法是「我的局域网 IP 地址是，" + spoken + "。」";
}

}  // namespace

bool RobotLcdDisplay::IsRotationAngle(int degrees) {
    return degrees >= 0 && degrees <= 270 && degrees % 90 == 0;
}

bool RobotLcdDisplay::SupportsRotation() const {
    // Cropped panels need calibrated offsets for each orientation.
    return display_ != nullptr && DISPLAY_OFFSET_X == 0 && DISPLAY_OFFSET_Y == 0;
}

void RobotLcdDisplay::ApplyRotation(int degrees) {
    // LVGL describes the panel orientation. Its 270-degree setting turns
    // content clockwise by 90 degrees on a stationary panel.
    static constexpr std::array rotations = {
        LV_DISPLAY_ROTATION_0,
        LV_DISPLAY_ROTATION_270,
        LV_DISPLAY_ROTATION_180,
        LV_DISPLAY_ROTATION_90,
    };
    lv_display_set_rotation(display_, rotations[degrees / 90]);
    rotation_degrees_ = degrees;
    if (HasPanel())
        LayoutPanel();
}

void RobotLcdDisplay::RestoreRotation() {
    if (!SupportsRotation()) {
        return;
    }
    const int degrees = Settings(kDisplaySettingsNamespace).GetInt(kRotationKey);
    if (degrees != 0 && IsRotationAngle(degrees)) {
        DisplayLockGuard lock(this);
        if (lock) {
            ApplyRotation(degrees);
        }
    }
}

esp_err_t RobotLcdDisplay::SaveRotation(int degrees) {
    if (!IsRotationAngle(degrees)) {
        return ESP_ERR_INVALID_ARG;
    }
    if (!SupportsRotation()) {
        return ESP_ERR_NOT_SUPPORTED;
    }
    if (degrees == rotation_degrees_) {
        return ESP_OK;
    }

    if (!Lock(250)) {
        return ESP_ERR_TIMEOUT;
    }
    if (wifi_provisioning_panel_ != nullptr) {
        Unlock();
        return ESP_ERR_INVALID_STATE;
    }
    nvs_handle_t nvs_handle;
    esp_err_t error = nvs_open(kDisplaySettingsNamespace, NVS_READWRITE, &nvs_handle);
    if (error == ESP_OK) {
        error = nvs_set_i32(nvs_handle, kRotationKey, degrees);
        if (error == ESP_OK) {
            error = nvs_commit(nvs_handle);
        }
        nvs_close(nvs_handle);
    }
    if (error == ESP_OK) {
        ApplyRotation(degrees);
    }
    Unlock();
    return error;
}

class CompactWifiBoardLCD : public WifiBoard {
private:
 
    Button boot_button_;
#ifdef CONFIG_ROBOT_CONTROL_BUTTONS
    Button volume_down_{ROBOT_VOLUME_DOWN_GPIO, false, 900};
    Button volume_up_{ROBOT_VOLUME_UP_GPIO};
#if CONFIG_ROBOT_OFFICE_USB
    Button stop_button_{ROBOT_STOP_GPIO, false, 2000};
#else
    Button stop_button_{ROBOT_STOP_GPIO};
#endif
    Button mic_mute_button_{ROBOT_MIC_MUTE_GPIO};
    bool volume_down_long_ = false;
#endif
    RobotLcdDisplay* display_;

    void InitializeSpi() {
        spi_bus_config_t buscfg = {};
        buscfg.mosi_io_num = DISPLAY_MOSI_PIN;
        buscfg.miso_io_num = GPIO_NUM_NC;
        buscfg.sclk_io_num = DISPLAY_CLK_PIN;
        buscfg.quadwp_io_num = GPIO_NUM_NC;
        buscfg.quadhd_io_num = GPIO_NUM_NC;
        buscfg.max_transfer_sz = DISPLAY_WIDTH * DISPLAY_HEIGHT * sizeof(uint16_t);
        ESP_ERROR_CHECK(spi_bus_initialize(SPI3_HOST, &buscfg, SPI_DMA_CH_AUTO));
    }

    void InitializeLcdDisplay() {
        esp_lcd_panel_io_handle_t panel_io = nullptr;
        esp_lcd_panel_handle_t panel = nullptr;
        // 液晶屏控制IO初始化
        ESP_LOGD(TAG, "Install panel IO");
        esp_lcd_panel_io_spi_config_t io_config = {};
        io_config.cs_gpio_num = DISPLAY_CS_PIN;
        io_config.dc_gpio_num = DISPLAY_DC_PIN;
        io_config.spi_mode = DISPLAY_SPI_MODE;
        io_config.pclk_hz = 40 * 1000 * 1000;
        io_config.trans_queue_depth = 10;
        io_config.lcd_cmd_bits = 8;
        io_config.lcd_param_bits = 8;
        ESP_ERROR_CHECK(esp_lcd_new_panel_io_spi(SPI3_HOST, &io_config, &panel_io));

        // 初始化液晶屏驱动芯片
        ESP_LOGD(TAG, "Install LCD driver");
        esp_lcd_panel_dev_config_t panel_config = {};
        panel_config.reset_gpio_num = DISPLAY_RST_PIN;
        panel_config.rgb_ele_order = DISPLAY_RGB_ORDER;
        panel_config.bits_per_pixel = 16;
#if defined(LCD_TYPE_ILI9341_SERIAL)
        ESP_ERROR_CHECK(esp_lcd_new_panel_ili9341(panel_io, &panel_config, &panel));
#elif defined(LCD_TYPE_GC9A01_SERIAL)
        ESP_ERROR_CHECK(esp_lcd_new_panel_gc9a01(panel_io, &panel_config, &panel));
        gc9a01_vendor_config_t gc9107_vendor_config = {
            .init_cmds = gc9107_lcd_init_cmds,
            .init_cmds_size = sizeof(gc9107_lcd_init_cmds) / sizeof(gc9a01_lcd_init_cmd_t),
        };        
#else
        ESP_ERROR_CHECK(esp_lcd_new_panel_st7789(panel_io, &panel_config, &panel));
#endif
        
        esp_lcd_panel_reset(panel);

        esp_lcd_panel_init(panel);
        esp_lcd_panel_invert_color(panel, DISPLAY_INVERT_COLOR);
        esp_lcd_panel_swap_xy(panel, DISPLAY_SWAP_XY);
        esp_lcd_panel_mirror(panel, DISPLAY_MIRROR_X, DISPLAY_MIRROR_Y);
#ifdef  LCD_TYPE_GC9A01_SERIAL
        panel_config.vendor_config = &gc9107_vendor_config;
#endif
        display_ = new RobotLcdDisplay(panel_io, panel, DISPLAY_WIDTH, DISPLAY_HEIGHT,
                                       DISPLAY_OFFSET_X, DISPLAY_OFFSET_Y, DISPLAY_MIRROR_X,
                                       DISPLAY_MIRROR_Y, DISPLAY_SWAP_XY);
        display_->RestoreRotation();
        TextChatServer::GetInstance().SetDisplay(display_);
    }

    void InitializeButtons() {
#ifdef CONFIG_ROBOT_CONTROL_BUTTONS
        volume_down_.OnPressDown([this]() { volume_down_long_ = false; });
        volume_down_.OnLongPress([this]() {
            volume_down_long_ = true;
            TextChatServer::GetInstance().HandleSpeakerMuteButton();
        });
        volume_down_.OnPressUp([this]() {
            if (!volume_down_long_) {
                TextChatServer::GetInstance().HandleVolumeButton(-5);
            }
        });
        volume_up_.OnPressDown([]() { TextChatServer::GetInstance().HandleVolumeButton(5); });
        stop_button_.OnClick([]() { TextChatServer::GetInstance().HandleStopButton(); });
        mic_mute_button_.OnClick([]() { TextChatServer::GetInstance().HandleMicMuteButton(); });
#if CONFIG_ROBOT_OFFICE_USB
        stop_button_.OnLongPress([]() {
            Application::GetInstance().Schedule(office_usb::ToggleMode);
        });
#endif
        ESP_LOGI(TAG, "Four control buttons enabled: volume-=%d volume+=%d stop=%d mic=%d",
                 ROBOT_VOLUME_DOWN_GPIO, ROBOT_VOLUME_UP_GPIO, ROBOT_STOP_GPIO, ROBOT_MIC_MUTE_GPIO);
#endif
        boot_button_.OnLongPress([this]() {
            if (IsOfflineMode()) {
                return;
            }
            Application::GetInstance().Schedule([this]() {
                const auto code = LightGatewayController::GetInstance().OpenConfigAuthorization();
                GetDisplay()->ShowNotification("Gateway code: " + code, 20000);
            });
        });
        boot_button_.OnClick([this]() {
#if CONFIG_ROBOT_OFFICE_USB
            if (IsOfflineMode()) {
                office_usb::ToggleRecording();
                return;
            }
#endif
            auto& app = Application::GetInstance();
            if (app.GetDeviceState() == kDeviceStateStarting) {
                EnterWifiConfigMode();
                return;
            }
            app.ToggleChatState();
        });
    }

    // 物联网初始化，添加对 AI 可见设备
    void InitializeTools() {
        robot_clock::RegisterTools();
        McpServer::GetInstance().AddTool(
            "self.network.get_local_ip",
            "查询小智当前 Wi-Fi 局域网 IPv4，并在支持的屏幕显示本机网页二维码。"
            "用户问你的 IP 地址是多少、怎么打开小智网页或要求显示本机网页二维码时，"
            "每次都调用此工具。中文语音只读返回的中文读法，逐位读数字，点要读出。"
            "若地址不可用，直接告知原因，不要猜测或沿用旧地址。"
            "For this robot's LAN IP only, not the router, Zigbee gateway or public IP.",
            PropertyList(),
            [this](const PropertyList&) -> ReturnValue { return QueryLocalIp(display_); });
        McpServer::GetInstance().AddTool(
            "self.audio_speaker.stop",
            "Immediately stop the current music, audio playback, spoken response, and active "
            "conversation. Use this tool whenever the user says 停止播放、停止音乐、别放了、"
            "停下来、安静、stop music, or stop playing. This stops only the current playback; "
            "the wake word remains available for the next request.",
            PropertyList(), [](const PropertyList&) -> ReturnValue {
                // Tool calls run on the application task. Defer the stop one turn so the MCP
                // success response is sent before the audio channel is closed.
                auto& app = Application::GetInstance();
                app.Schedule([&app]() {
                    robot_clock::Stop();
                    app.StopCurrentPlayback(false);
                });
                return true;
            });
        LightGatewayController::GetInstance().RegisterTools();
        home_inventory::RegisterTool();
    }

public:
    CompactWifiBoardLCD() :
        boot_button_(BOOT_BUTTON_GPIO) {
        InitializeSpi();
        InitializeLcdDisplay();
        InitializeButtons();
        InitializeTools();
        if (DISPLAY_BACKLIGHT_PIN != GPIO_NUM_NC) {
            GetBacklight()->RestoreBrightness();
        }
        
    }

#if CONFIG_ROBOT_OFFICE_USB
    bool IsOfflineMode() const override { return office_usb::IsOfficeMode(); }

    void StartNetwork() override {
        if (IsOfflineMode()) {
            office_usb::Start();
        } else {
            WifiBoard::StartNetwork();
        }
    }
#endif

    virtual Led* GetLed() override {
        static SingleLed led(BUILTIN_LED_GPIO);
        return &led;
    }

    virtual AudioCodec* GetAudioCodec() override {
#ifdef AUDIO_I2S_METHOD_SIMPLEX
        static NoAudioCodecSimplex audio_codec(AUDIO_INPUT_SAMPLE_RATE, AUDIO_OUTPUT_SAMPLE_RATE,
            AUDIO_I2S_SPK_GPIO_BCLK, AUDIO_I2S_SPK_GPIO_LRCK, AUDIO_I2S_SPK_GPIO_DOUT, AUDIO_I2S_MIC_GPIO_SCK, AUDIO_I2S_MIC_GPIO_WS, AUDIO_I2S_MIC_GPIO_DIN);
#else
        static NoAudioCodecDuplex audio_codec(AUDIO_INPUT_SAMPLE_RATE, AUDIO_OUTPUT_SAMPLE_RATE,
            AUDIO_I2S_GPIO_BCLK, AUDIO_I2S_GPIO_WS, AUDIO_I2S_GPIO_DOUT, AUDIO_I2S_GPIO_DIN);
#endif
        return &audio_codec;
    }

    virtual Display* GetDisplay() override {
        return display_;
    }

    virtual Backlight* GetBacklight() override {
        if (DISPLAY_BACKLIGHT_PIN != GPIO_NUM_NC) {
            static PwmBacklight backlight(DISPLAY_BACKLIGHT_PIN, DISPLAY_BACKLIGHT_OUTPUT_INVERT);
            return &backlight;
        }
        return nullptr;
    }
};

DECLARE_BOARD(CompactWifiBoardLCD);
