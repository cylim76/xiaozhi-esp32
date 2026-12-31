#ifndef OFFICE_INVENTORY_H
#define OFFICE_INVENTORY_H

#include <cstdint>
#include <expected>
#include <span>
#include <string>
#include "office_status.h"

namespace office_inventory {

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
