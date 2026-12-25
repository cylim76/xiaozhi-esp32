#ifndef OFFICE_INVENTORY_H
#define OFFICE_INVENTORY_H

#include <expected>
#include <span>
#include <string>

namespace office_inventory {

bool HasAddress();
std::expected<std::string, std::string> Configure(std::string address, std::string model, bool clear);
bool CanQuery();
std::string Query(std::span<const char> pcm);

}  // namespace office_inventory

#endif
