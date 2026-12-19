#include "robot_lcd_display.h"

#include "config.h"

#ifdef CONFIG_ROBOT_I2C_TOUCH
#include "robot_cst836u.h"

#include <driver/i2c_master.h>
#include <esp_log.h>
#include <esp_lvgl_port.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>

namespace {
constexpr char kTag[] = "RobotTouch";

bool ReadReport(i2c_master_dev_handle_t device, cst836u::Report& report) {
    return i2c_master_transmit_receive(device, &cst836u::kTouchCount, 1, report.data(),
                                       report.size(), 20) == ESP_OK;
}

void ReadPointer(lv_indev_t* input, lv_indev_data_t* data) {
    auto device = static_cast<i2c_master_dev_handle_t>(lv_indev_get_driver_data(input));
    cst836u::Report report{};
    data->state = ReadReport(device, report) && cst836u::Decode(report, data->point)
                      ? LV_INDEV_STATE_PRESSED
                      : LV_INDEV_STATE_RELEASED;
}

void IRAM_ATTR TouchInterrupt(void* input) {
    // The LVGL task performs all I2C reads, including polling for finger-up.
    lvgl_port_task_wake(LVGL_PORT_EVENT_TOUCH, input);
}

bool ResetController() {
    gpio_config_t pins{};
    pins.pin_bit_mask = 1ULL << ROBOT_TP_INT;
    pins.mode = GPIO_MODE_INPUT;
    pins.pull_up_en = GPIO_PULLUP_ENABLE;
    if (gpio_config(&pins) != ESP_OK)
        return false;
    pins.pin_bit_mask = 1ULL << ROBOT_TP_RST;
    pins.mode = GPIO_MODE_OUTPUT;
    pins.pull_up_en = GPIO_PULLUP_DISABLE;
    if (gpio_config(&pins) != ESP_OK || gpio_set_level(ROBOT_TP_RST, 0) != ESP_OK)
        return false;
    vTaskDelay(pdMS_TO_TICKS(20));
    if (gpio_set_level(ROBOT_TP_RST, 1) != ESP_OK)
        return false;
    vTaskDelay(pdMS_TO_TICKS(100));
    return true;
}
}  // namespace
#endif

void RobotLcdDisplay::InitTouch() {
#ifdef CONFIG_ROBOT_I2C_TOUCH
    touch_name_ = "CST836U 未连接或未响应";
    i2c_master_bus_config_t bus_config{};
    bus_config.i2c_port = I2C_NUM_0;
    bus_config.sda_io_num = ROBOT_TP_SDA;
    bus_config.scl_io_num = ROBOT_TP_SCL;
    bus_config.clk_source = I2C_CLK_SRC_DEFAULT;
    bus_config.glitch_ignore_cnt = 7;
    bus_config.flags.enable_internal_pullup = true;
    i2c_master_bus_handle_t bus = nullptr;
    if (i2c_new_master_bus(&bus_config, &bus) != ESP_OK) {
        ESP_LOGW(kTag, "No free touch bus, using web controls");
        return;
    }
    i2c_device_config_t config{};
    config.dev_addr_length = I2C_ADDR_BIT_LEN_7;
    config.device_address = cst836u::kAddress;
    config.scl_speed_hz = 100000;
    i2c_master_dev_handle_t device = nullptr;
    if (ResetController() && i2c_master_bus_add_device(bus, &config, &device) == ESP_OK) {
        // Verify register access after reset. Never require a CST816-specific chip ID.
        cst836u::Report report{};
        for (int attempt = 0; attempt < 3; ++attempt) {
            if (!ReadReport(device, report)) {
                vTaskDelay(pdMS_TO_TICKS(30));
                continue;
            }
            auto* input = lv_indev_create();
            if (!input)
                break;
            lv_indev_set_type(input, LV_INDEV_TYPE_POINTER);
            lv_indev_set_display(input, display_);
            lv_indev_set_driver_data(input, device);
            lv_indev_set_read_cb(input, ReadPointer);
            const auto service = gpio_install_isr_service(0);
            if ((service != ESP_OK && service != ESP_ERR_INVALID_STATE) ||
                gpio_set_intr_type(ROBOT_TP_INT, GPIO_INTR_NEGEDGE) != ESP_OK ||
                gpio_isr_handler_add(ROBOT_TP_INT, TouchInterrupt, input) != ESP_OK) {
                ESP_LOGW(kTag, "Touch interrupt unavailable, polling instead");
            }
            touch_name_ = "CST836U（0x15 已响应）";
            ESP_LOGI(kTag, "CST836U touch registers accessible at 0x15");
            return;
        }
        i2c_master_bus_rm_device(device);
    }
    gpio_reset_pin(ROBOT_TP_RST);
    gpio_reset_pin(ROBOT_TP_INT);
    i2c_del_master_bus(bus);
    ESP_LOGW(kTag, "CST836U unavailable, using web controls");
#endif
}
