#pragma once

#include <string>

namespace office_inventory {
struct Status {
    bool enabled = false;
    bool configured = false;
    bool speak = true;
    bool last_was_check = false;
    std::string state, device, detail, last_error;
};
}  // namespace office_inventory
