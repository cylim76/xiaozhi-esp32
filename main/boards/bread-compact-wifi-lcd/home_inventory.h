#pragma once

#include <expected>
#include <string>

namespace home_inventory {

std::string ServerAddress();
std::expected<std::string, std::string> SaveAndConnect(std::string address);
void RegisterTool();

}  // namespace home_inventory
