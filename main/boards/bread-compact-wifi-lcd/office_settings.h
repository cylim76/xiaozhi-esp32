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

// Cleartext is only for an explicitly selected, isolated RFC 1918 demo endpoint.
// Numeric, canonical IPv4 avoids DNS rebinding and alternative host spellings.
inline bool PrivateIPv4(std::string_view host) {
    unsigned octets[4]{};
    for (int i = 0; i < 4; ++i) {
        const auto dot = host.find('.');
        if ((dot == host.npos) != (i == 3))
            return false;
        const auto part = host.substr(0, dot);
        if (part.empty() || (part.size() > 1 && part[0] == '0'))
            return false;
        const auto [end, ec] = std::from_chars(part.data(), part.data() + part.size(), octets[i]);
        if (ec != std::errc{} || end != part.data() + part.size() || octets[i] > 255)
            return false;
        if (i != 3)
            host.remove_prefix(dot + 1);
    }
    return octets[0] == 10 || (octets[0] == 172 && octets[1] >= 16 && octets[1] <= 31) ||
           (octets[0] == 192 && octets[1] == 168);
}

inline bool ValidAddress(std::string_view address) {
    const bool demo = address.starts_with("http://");
    if ((!demo && !address.starts_with("https://")) || address.size() > 160) {
        return false;
    }
    address.remove_prefix(demo ? 7 : 8);
    const auto colon = address.find(':');
    const auto host = address.substr(0, colon);
    if ((demo && !PrivateIPv4(host)) || host.empty() || !Alnum(host.front()) ||
        !Alnum(host.back()) || !std::all_of(host.begin(), host.end(), [](unsigned char c) {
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

// The device appends the enrollment or query path itself.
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
        if (now < retry_at_ || now < blocked_until_)
            return {};
        char digits[5];
        std::snprintf(digits, sizeof(digits), "%04u", static_cast<unsigned>(random % 10000));
        code_ = digits;
        retry_at_ = now + 5'000'000;
        expires_at_ = now + 60'000'000;
        return code_;
    }

    bool Accept(std::string_view value, int64_t now) {
        if (code_.empty() || now >= expires_at_ || now < blocked_until_)
            return false;
        if (value != code_) {
            if (++failures_ >= 3) {
                code_.clear();
                failures_ = 0;
                blocked_until_ = now + 60'000'000;
            }
            return false;
        }
        failures_ = 0;
        code_.clear();
        return true;
    }
    bool Blocked(int64_t now) const { return now < blocked_until_; }

private:
    std::string code_;
    unsigned failures_ = 0;
    int64_t blocked_until_ = 0;
    int64_t expires_at_ = 0;
    int64_t retry_at_ = 0;
};

}  // namespace office_settings
