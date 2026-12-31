#ifndef OFFICE_USB_H
#define OFFICE_USB_H

namespace office_usb {

inline constexpr char kSettings[] = "robot_mode";
inline constexpr char kOfficeKey[] = "office";

void SetEnabled(bool enabled);
bool EnterpriseEnabled();
bool RecordingBusy();
// Serializes touchscreen and web changes against local capture.
bool BeginSettings();
void EndSettings();
void Start();
void ToggleRecording();

}  // namespace office_usb

#endif
