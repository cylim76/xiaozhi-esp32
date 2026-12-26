#pragma once

#include <algorithm>
#include <charconv>
#include <cstdint>
#include <cstdio>
#include <string>
#include <string_view>

namespace office_settings {

inline bool Alnum(unsigned char c) {
    return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
}

inline bool ValidAddress(std::string_view address) {
    if (!address.starts_with("https://") || address.size() <= 8 || address.size() > 160) {
        return false;
    }
    address.remove_prefix(8);
    const auto colon = address.find(':');
    const auto host = address.substr(0, colon);
    if (host.empty() || !Alnum(host.front()) || !Alnum(host.back()) ||
        !std::all_of(host.begin(), host.end(), [](unsigned char c) {
            return Alnum(c) || c == '.' || c == '-';
        })) {
        return false;
    }
    if (colon == std::string_view::npos) {
        return true;
    }
    const auto port = address.substr(colon + 1);
    unsigned value = 0;
    const auto [end, error] = std::from_chars(port.data(), port.data() + port.size(), value);
    return error == std::errc{} && end == port.data() + port.size() && value > 0 && value <= 65535;
}

inline bool ValidModel(std::string_view model) {
    return model.empty() || (model.size() <= 64 && Alnum(model.front()) && Alnum(model.back()) &&
        std::all_of(model.begin(), model.end(), [](unsigned char c) {
            return Alnum(c) || c == '.' || c == '_' || c == '/' || c == '-';
        }));
}

inline bool ValidPin(std::string_view pin) {
    return pin.size() == 64 && pin.find_first_not_of("0123456789abcdef") == std::string_view::npos;
}

// The service appends /api/devices/register and /api/office/inventory/voice itself.
inline bool NormalizeAddress(std::string& address) {
    if (address.ends_with('/'))
        address.pop_back();
    if (address.size() > 12 && address.ends_with("/api"))
        address.resize(address.size() - 4);
    return ValidAddress(address);
}

// The HTTP task owns this short-lived challenge. It never authorizes Zigbee changes.
class ScreenCode {
public:
    std::string Issue(uint32_t random, int64_t now) {
        if (now < retry_at_)
            return {};
        char digits[9];
        std::snprintf(digits, sizeof(digits), "%08lx", static_cast<unsigned long>(random));
        code_ = digits;
        retry_at_ = now + 5'000'000;
        expires_at_ = now + 60'000'000;
        attempts_ = 5;
        return code_;
    }

    bool Accept(std::string_view value, int64_t now) {
        if (!attempts_ || now >= expires_at_)
            return false;
        --attempts_;
        if (value != code_)
            return false;
        attempts_ = 0;
        code_.clear();
        return true;
    }

private:
    std::string code_;
    int64_t expires_at_ = 0;
    int64_t retry_at_ = 0;
    unsigned attempts_ = 0;
};

}  // namespace office_settings
