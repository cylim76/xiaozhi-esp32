#ifndef ROBOT_LCD_DISPLAY_H
#define ROBOT_LCD_DISPLAY_H

#include "display/lcd_display.h"

#include <esp_err.h>

class RobotLcdDisplay : public SpiLcdDisplay {
public:
    using SpiLcdDisplay::SpiLcdDisplay;

    static bool IsRotationAngle(int degrees);
    bool SupportsRotation() const;
    int rotation_degrees() const { return rotation_degrees_; }
    void RestoreRotation();
    esp_err_t SaveRotation(int degrees);

private:
    void ApplyRotation(int degrees);
    int rotation_degrees_ = 0;
};

#endif  // ROBOT_LCD_DISPLAY_H
