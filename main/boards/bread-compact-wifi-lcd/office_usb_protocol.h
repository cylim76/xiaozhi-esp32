#ifndef OFFICE_USB_PROTOCOL_H
#define OFFICE_USB_PROTOCOL_H

#include <charconv>
#include <cstdint>
#include <cstdio>
#include <string_view>

namespace office_usb {

constexpr size_t kMaxLine = 160;
constexpr size_t kMaxOutputLine = 1024;
constexpr std::string_view kPrefix = "{\"protocol_version\":\"0.1.0-usb.draft.1\",\"type\":\"";
constexpr std::string_view kSeparator = "\",\"request_id\":\"";
constexpr std::string_view kSuffix = "\",\"payload\":{}}";

enum class RecordingRoute { Disabled, Usb, Wifi };

constexpr RecordingRoute SelectRoute(bool office, bool bridge, bool wifi) {
    if (!office) {
        return RecordingRoute::Disabled;
    }
    if (bridge) {
        return RecordingRoute::Usb;
    }
    return wifi ? RecordingRoute::Wifi : RecordingRoute::Disabled;
}

struct Frame {
    std::string_view type;
    uint64_t id;
};

inline bool ParseFrame(std::string_view line, Frame& frame) {
    if (!line.starts_with(kPrefix) || !line.ends_with(kSuffix)) {
        return false;
    }
    line.remove_prefix(kPrefix.size());
    line.remove_suffix(kSuffix.size());
    const auto separator = line.find(kSeparator);
    if (separator == std::string_view::npos || separator == 0) {
        return false;
    }
    const auto id = line.substr(separator + kSeparator.size());
    if (id.size() != 16 || id.find_first_not_of("0123456789abcdef") != std::string_view::npos) {
        return false;
    }
    uint64_t number = 0;
    const auto result = std::from_chars(id.data(), id.data() + id.size(), number, 16);
    if (result.ec != std::errc{} || number == 0) {
        return false;
    }
    frame = {line.substr(0, separator), number};
    return true;
}

inline std::string_view EncodeFrame(char (&buffer)[kMaxOutputLine + 1], const char* type,
                                    uint64_t id, const char* payload) {
    const auto size = std::snprintf(buffer, sizeof(buffer), "%s%s%s%016llx\",\"payload\":%s}\n", kPrefix.data(),
                                   type, kSeparator.data(), static_cast<unsigned long long>(id),
                                   payload);
    if (size <= 0 || static_cast<size_t>(size) >= sizeof(buffer)) {
        return {};
    }
    return {buffer, static_cast<size_t>(size)};
}

class FrameReader {
public:
    bool Read(uint8_t byte, Frame& frame) {
        if (byte == '\n') {
            const size_t size = length_ - (length_ != 0 && line_[length_ - 1] == '\r');
            const bool valid = !discard_ && size <= kMaxLine && ParseFrame({line_, size}, frame);
            length_ = 0;
            discard_ = false;
            return valid;
        }
        if (length_ == sizeof(line_) || (length_ != 0 && line_[length_ - 1] == '\r') ||
            ((byte < 0x20 || byte > 0x7e) && byte != '\r')) {
            discard_ = true;
        }
        if (!discard_) {
            line_[length_++] = static_cast<char>(byte);
        }
        return false;
    }

private:
    char line_[kMaxLine + 1]{};
    size_t length_ = 0;
    bool discard_ = false;
};

}  // namespace office_usb

#endif
