"""Run the board's actual enrollment, storage, refresh and lookup logic on a host."""
from pathlib import Path
import json
import os
import shlex
import shutil
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]
BOARD = ROOT / "main/boards/bread-compact-wifi-lcd"
REGISTER = "/api/devices/register"
QUERY = "/api/office/inventory/query"


def compile_driver(output):
    firmware = (BOARD / "office_inventory.cc").read_text()

    def section(begin, end):
        first = firmware.index(begin)
        return firmware[first:firmware.index(end, first)]

    driver = r"""
#include <cassert>
#include <iostream>
#include <map>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include "cjson_utils.h"
#include "office_inventory.h"
#include "office_settings.h"
#include "office_usb.h"

constexpr int ESP_OK = 0, ESP_ERR_NVS_NOT_FOUND = 1, NVS_READWRITE = 1, kDeviceStateIdle = 0;
using nvs_handle_t = int;
std::map<std::string, std::string> flash;
int nvs_open(const char*, int, int* out) { *out = 1; return 0; }
int nvs_set_str(int, const char* k, const char* v) { flash[k] = v; return 0; }
int nvs_set_u8(int, const char* k, int v) { flash[k] = v ? "1" : "0"; return 0; }
int nvs_erase_key(int, const char* k) { flash.erase(k); return 0; }
int nvs_commit(int) { return 0; }
void nvs_close(int) {}
struct Settings {
    Settings(const char*) {}
    std::string GetString(const char* key) { return flash[key]; }
    bool GetBool(const char* key, bool fallback) {
        return flash.count(key) ? flash[key] == "1" : fallback;
    }
};
namespace office_usb {
bool enabled = false;
void SetEnabled(bool value) { enabled = value; }
bool EnterpriseEnabled() { return enabled; }
bool BeginSettings() { return true; }
void EndSettings() {}
bool RecordingBusy() { return false; }
}
int64_t now = 1;
int64_t esp_timer_get_time() { return now; }
std::string screen, screen_role;
bool wifi = true;
struct Board {
    static Board& GetInstance() { static Board b; return b; }
    bool IsConnected() { return wifi; }
    std::string GetUuid() { return "fixture-00000010"; }
    int GetDeviceState() { return kDeviceStateIdle; }
    bool IsCriticalActionActive() { return false; }
    Board* GetDisplay() { return this; }
    void SetChatMessage(const char* role, const char* s) { screen_role = role; screen = s; }
    void RefreshControls() {}
    void Schedule(auto fn) { fn(); }
};
using Application = Board;
using TextChatServer = Board;
using WifiManager = Board;
struct PropertyList {
    std::string message;
    const PropertyList& operator[](const char* name) const {
        assert(std::string(name) == "message");
        return *this;
    }
    template<class T> T value() const { return message; }
};
using ToolResult = std::expected<std::string, std::string>;
namespace office_inventory {
constexpr char kProfileKey[] = "office_profile";
constexpr char kUnreachable[] = "offline";
""" + section("struct Profile {", "thread_local bool pin_mismatch") + r"""
using namespace office_settings;
""" + section("Profile ReadProfile()", "std::string NewCredential") + r"""
std::string NewCredential() { return std::string(43, 'A'); }
std::string simulate;
int checks = 0;
std::expected<CJsonUniquePtr, std::string> Post(const Profile& profile, const char* path,
        const char*, std::span<const char> body, const std::string* = nullptr, bool* retryable = nullptr) {
    if (!simulate.empty()) {
        assert(retryable && std::string_view(path) == "/api/devices/register");
        ++checks;
        if (simulate == "timeout") {
            *retryable = true;
            return std::unexpected("连接服务器超时");
        }
        if (simulate == "certificate")
            return std::unexpected("HTTPS 证书验证失败");
        return CJsonUniquePtr(cJSON_Parse(simulate.c_str()));
    }
    if (profile.address == "https://down.example") return std::unexpected("unreachable");
    assert(profile.address == "https://test.example");
    assert(profile.credential == std::string(43, 'A'));
    std::cout << path << " " << std::string(body.begin(), body.end()) << std::endl;
    std::string response;
    assert(std::getline(std::cin, response));
    return CJsonUniquePtr(cJSON_Parse(response.c_str()));
}
""" + section("std::string_view Field(", "using HttpHandle") + section("bool ValidId(", "std::expected<CJsonUniquePtr") + section("bool HasAddress()", "// Both periodic") + r"""
} // anonymous
} // office_inventory
int main() {
    using namespace office_inventory;
    const PropertyList q{"帮我查一下3160的库存"};
    Restore();
    assert(!Lookup(q));
    assert(Configure(true, "https://test.example/api", "", "", false, false, true));
    assert(ReadStatus().state == "pending" && !Lookup(q));
    const auto original = flash;
    assert(!Configure(true, "https://down.example", "", "", false, false, false));
    assert(flash == original);
    now += 6000000;
    RefreshEnrollment();
    assert(ReadStatus().state == "approved");
    // Exercise the live status timers without adding calls to the HTTPS fixture.
    simulate = "timeout";
    now += 61000000;
    RefreshEnrollment();
    assert(ReadStatus().state == "retrying" && ReadStatus().last_was_check);
    now += 4900000;
    RefreshEnrollment();
    assert(ReadStatus().state == "retrying");
    now += 100000;
    RefreshEnrollment();
    assert(ReadStatus().state == "offline" && flash == original);
    assert(ReadStatus().detail == "连接服务器超时" && checks == 2);
    simulate = R"({"protocol_version":"0.1.0-device.draft.1","status":"approved","device_id":"aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa"})";
    now += 14900000;
    RefreshEnrollment();
    assert(ReadStatus().state == "offline" && checks == 2);
    now += 100000;
    RefreshEnrollment();
    assert(ReadStatus().state == "approved" && ReadStatus().last_error == "连接服务器超时");
    simulate = "certificate";
    now += 61000000;
    RefreshEnrollment();
    assert(ReadStatus().state == "offline" && checks == 4 && flash == original);
    simulate.clear();
    auto first = Lookup(q);
    assert(ReadStatus().last_error.empty());
    assert(screen_role == "office_candidates");
    assert(first && first->find("SYN3160B") != std::string::npos);
    assert(!Toggle() && !Lookup(q));
    assert(!Toggle());
    assert(Configure(true, "", "", "", false, false, false));
    Restore();
    assert(!ReadStatus().speak && ReadStatus().enabled);
    auto detail = Lookup({"第二个"});
    assert(detail && detail->find("04-1-DD-02-A") == std::string::npos);
    assert(screen_role == "office_inventory");
    assert(screen.find("04-1-DD-02-A") != std::string::npos);
    now += 61000000;
    RefreshEnrollment();
    assert(ReadStatus().state == "revoked" && !Lookup(q));
    wifi = false;
    now += 61000000;
    RefreshEnrollment();
    wifi = true;
    assert(ReadStatus().state == "revoked" && !Lookup(q));
    assert(Configure(false, "", "", "", false, false, false));
    assert(!ReadStatus().enabled && HasAddress());
}
"""
    compiler = shlex.split(os.environ.get("CXX", "c++"))
    if not compiler or not shutil.which(compiler[0]):
        raise unittest.SkipTest("requires C++23")
    flags = shlex.split(os.environ.get("MCP_CJSON_CFLAGS", "-I/usr/include/cjson"))
    libs = shlex.split(os.environ.get("MCP_CJSON_LIBS", "-lcjson"))
    probe = subprocess.run(compiler + ["-std=c++23", *flags, "-x", "c++", "-", *libs,
                                       "-o", str(output.parent / "office-probe")],
                           input="#include <expected>\n#include <cJSON.h>\nint main(){cJSON_Delete(nullptr);}",
                           text=True, capture_output=True)
    if probe.returncode:
        raise unittest.SkipTest("requires host C++23 and cJSON")
    subprocess.run(compiler + ["-std=c++23", "-fno-exceptions", "-I" + str(BOARD), "-I" + str(ROOT/"main"),
                               *flags, "-x", "c++", "-", *libs, "-o", str(output)],
                   input=driver, text=True, check=True)


class OfficeInventoryTest(unittest.TestCase):
    def test_normal_conversation(self):
        with tempfile.TemporaryDirectory() as work:
            exe = Path(work) / "inventory"
            compile_driver(exe)

            def approval(state):
                return dict(protocol_version="0.1.0-device.draft.1", device_id="a"*32, status=state)

            def result(answer, status="ok"):
                return dict(protocol_version="0.1.0-office-query.draft.1", status=status, answer=answer)

            responses = [approval("pending"), approval("approved"), result("1. SYN3160A\n2. SYN3160B", "choose_model"),
                         approval("approved"), result("04-1-DD-02-A"), approval("revoked")]
            run = subprocess.run([exe], text=True, check=True, stdout=subprocess.PIPE, timeout=10,
                                 input="".join(json.dumps(item) + "\n" for item in responses))
            calls = [line.split(" ", 1) for line in run.stdout.splitlines()]
            self.assertEqual([path for path, _ in calls], [REGISTER, REGISTER, QUERY, REGISTER, QUERY, REGISTER])
            self.assertEqual(json.loads(calls[0][1])["purpose"], "office_robot")
            self.assertEqual(json.loads(calls[2][1]), {"message": "帮我查一下3160的库存"})
            self.assertEqual(json.loads(calls[4][1]), {"message": "第二个"})
