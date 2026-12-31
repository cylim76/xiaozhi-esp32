#ifndef OFFICE_INVENTORY_H
#define OFFICE_INVENTORY_H

#include <expected>
#include <cstdint>
#include <span>
#include <string>

namespace office_inventory {

struct Status {
    bool enabled = false;
    bool configured = false;
    bool speak = true;
    std::string state, device, detail;
};
void RegisterTool();
void Restore();
Status ReadStatus();
const char* Toggle();
bool HasAddress();
std::expected<std::string, std::string> Configure(bool enabled, std::string address,
                                                  std::string model, std::string pin, bool clear,
                                                  bool usb_only, bool speak);
bool CanQuery();
struct Answer {
    std::string text;
    std::string speech_id;
    uint8_t speech_parts = 0;
    bool failed = true;
};
Answer Query(std::span<const char> pcm);
void PlayAnswer(const std::string& speech_id, uint32_t playback_generation, uint8_t parts);

}  // namespace office_inventory

#endif
