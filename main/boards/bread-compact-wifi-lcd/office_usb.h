#ifndef OFFICE_USB_H
#define OFFICE_USB_H

namespace office_usb {

inline constexpr char kSettings[] = "robot_mode";
inline constexpr char kOfficeKey[] = "office";

bool IsOfficeMode();
bool EnterpriseEnabled();
bool RecordingBusy();
// The web server serializes updates. Never accept a second change during a reboot.
bool BeginSettings();
void EndSettings(bool restart);
void Start();
void ToggleRecording();

}  // namespace office_usb

#endif
