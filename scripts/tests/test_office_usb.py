"""Check the actual office USB framing and recovery on a host compiler."""

from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest


BOARD_DIR = Path(__file__).resolve().parents[2] / "main/boards/bread-compact-wifi-lcd"


class OfficeUsbTest(unittest.TestCase):
    @unittest.skipUnless(shutil.which("c++"), "needs a C++ compiler")
    def test_partial_lines_limits_and_recovery(self):
        source = r'''
#include "office_usb_protocol.h"
#include "office_settings.h"

#include <cassert>
#include <string>

int main() {
    using namespace office_usb;
    static_assert(SelectRoute(false, true, true) == RecordingRoute::Disabled);
    static_assert(SelectRoute(true, true, true) == RecordingRoute::Usb);
    static_assert(SelectRoute(true, true, false) == RecordingRoute::Usb);
    static_assert(SelectRoute(true, false, true) == RecordingRoute::Wifi);
    static_assert(SelectRoute(true, false, false) == RecordingRoute::Disabled);
    std::string address = "https://office.example:8443/api/";
    assert(office_settings::NormalizeAddress(address));
    assert(address == "https://office.example:8443");
    std::string root = "https://192.0.2.12/";
    assert(office_settings::NormalizeAddress(root) && root == "https://192.0.2.12");
    for (std::string bad : {"", "http://office.example", "https://", "https://user@example.com",
                            "https://example:0", "https://example:65536", "https://example/api/other",
                            "https://example/api?secret=1", "https://example#test"}) {
        assert(!office_settings::NormalizeAddress(bad));
    }
    office_settings::ScreenCode auth;
    assert(!auth.Accept("", 100));
    auto issued = auth.Issue(0xabcd, 200);
    assert(issued == "0000abcd" && auth.Issue(12, 201).empty());
    assert(!auth.Accept("bad-code", 202));
    assert(auth.Accept(issued, 203) && !auth.Accept(issued, 204));
    issued = auth.Issue(2, 6000000);
    assert(!auth.Accept(issued, 66000000));
    issued = auth.Issue(3, 70000000);
    for (int i = 0; i < 5; ++i) assert(!auth.Accept("ffffffff", 70000001 + i));
    assert(!auth.Accept(issued, 70000010));
    constexpr uint64_t id = 0x52e328fa00000000ULL;
    char output[kMaxOutputLine + 1];
    auto hello = EncodeFrame(output, "hello", id, "{}");
    assert(hello == "{\"protocol_version\":\"0.1.0-usb.draft.1\",\"type\":\"hello\","
                    "\"request_id\":\"52e328fa00000000\",\"payload\":{}}\n");

    FrameReader reader;
    Frame frame{};
    for (char byte : hello.substr(0, hello.size() - 1))
        assert(!reader.Read(byte, frame));
    assert(!reader.Read('\r', frame));
    assert(reader.Read('\n', frame));
    assert(frame.id == id && frame.type == "hello");

    for (size_t i = 0; i < kMaxLine + 5; ++i)
        assert(!reader.Read('x', frame));
    assert(!reader.Read('\n', frame));
    assert(!reader.Read(0, frame));
    for (char byte : hello)
        assert(!reader.Read(byte, frame));

    auto reply = EncodeFrame(output, "accepted", id + 1, "{}");
    for (char byte : reply.substr(0, reply.size() - 1))
        assert(!reader.Read(byte, frame));
    assert(reader.Read('\n', frame));
    assert(frame.id == id + 1 && frame.type == "accepted");

    auto payload = "{\"index\":0,\"pcm\":\"" + std::string(856, 'A') + "\"}";
    auto audio = EncodeFrame(output, "audio", id + 1, payload.c_str());
    assert(audio.size() > kMaxLine && audio.size() < kMaxOutputLine);
    assert(audio.ends_with("\"}}\n"));
}
'''
        with tempfile.TemporaryDirectory() as directory:
            binary = Path(directory) / "office-wire"
            subprocess.run(
                ["c++", "-std=c++20", "-Wall", "-Wextra", "-Werror", "-I", str(BOARD_DIR),
                 "-x", "c++", "-", "-o", str(binary)],
                input=source, text=True, check=True,
            )
            subprocess.run([binary], check=True)
