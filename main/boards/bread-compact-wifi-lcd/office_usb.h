#ifndef OFFICE_USB_H
#define OFFICE_USB_H

namespace office_usb {

bool IsOfficeMode();
bool EnterpriseEnabled();
bool RecordingBusy();
void ToggleMode();
void Start();
void ToggleRecording();

}  // namespace office_usb

#endif
