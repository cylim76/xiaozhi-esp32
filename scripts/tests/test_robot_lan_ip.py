"""Run the LCD board's LAN IP tool with simulated station and panel states."""

import os
from pathlib import Path
import shlex
import shutil
import subprocess
import tempfile
import unittest


BOARD = Path(__file__).resolve().parents[2] / 'main/boards/bread-compact-wifi-lcd'


class RobotLanIpTest(unittest.TestCase):
    def test_station_ip_and_spoken_digits(self):
        compiler = shlex.split(os.environ.get("CXX", "c++"))
        if os.name != 'posix' or not compiler or not shutil.which(compiler[0]):
            self.skipTest('requires a POSIX host with a C++ compiler')

        source = (BOARD / 'compact_wifi_board_lcd.cc').read_text(encoding='utf-8')
        start = source.index('std::string QueryLocalIp(')
        function = source[start:source.index('\n}', start) + 2]
        driver = r"""
#include <arpa/inet.h>
#include <cassert>
#include <string>

struct WifiManager {
    bool connected = true, provisioning = false;
    std::string ip;
    static WifiManager& GetInstance() { static WifiManager wifi; return wifi; }
    bool IsConfigMode() const { return provisioning; }
    bool IsConnected() const { return connected; }
    std::string GetIpAddress() const { return ip; }
};
struct RobotLcdDisplay {
    bool HasPanel() const { return enabled; }
    const RobotLcdDisplay& controls() const { return *this; }
    bool enabled = true;
    std::string ip;
} panel;
enum class PanelAction { Network };
struct TextChatServer {
    static TextChatServer& GetInstance() { static TextChatServer server; return server; }
    int opens = 0;
    bool switching = false;
    void HandleControl(PanelAction action, int value) {
        assert(action == PanelAction::Network && value == 1);
        ++opens;
        panel.ip = switching ? "" : WifiManager::GetInstance().ip;
    }
};
""" + function + r"""
int main() {
    auto& wifi = WifiManager::GetInstance();
    auto& web = TextChatServer::GetInstance();
    wifi.ip = "192.0.2.105";
    for (int i = 0; i < 2; ++i) {
        auto answer = QueryLocalIp(&panel);
        assert(answer.find(wifi.ip) != std::string::npos);
        assert(answer.find("一九二，点，零，点，二，点，一零五") != std::string::npos);
        assert(panel.ip == wifi.ip && web.opens == i + 1);
    }
    wifi.ip = "198.51.100.237";
    auto answer = QueryLocalIp(&panel);
    assert(answer.find("一九八，点，五一，点，一零零，点，二三七") != std::string::npos);
    assert(panel.ip == wifi.ip && web.opens == 3);
    wifi.provisioning = true;
    assert(QueryLocalIp(&panel).find(wifi.ip) == std::string::npos);
    wifi.provisioning = false;
    wifi.connected = false;
    assert(QueryLocalIp(&panel).find(wifi.ip) == std::string::npos);
    wifi.connected = true;
    for (auto invalid : {"", "0.0.0.0", "255.255.255.255", "1.2.3", "192.0.2.256", "bad"}) {
        wifi.ip = invalid;
        assert(QueryLocalIp(&panel).find("没有取得") != std::string::npos);
    }
    assert(web.opens == 3);
    wifi.ip = "203.0.113.46";
    web.switching = true;
    assert(QueryLocalIp(&panel).find(wifi.ip) == std::string::npos);
    panel.enabled = false;
    assert(QueryLocalIp(&panel).find("二零三，点，零，点，一一三，点，四六") != std::string::npos);
    assert(QueryLocalIp(nullptr).find(wifi.ip) != std::string::npos);
    assert(web.opens == 4);
}
"""
        with tempfile.TemporaryDirectory() as tmp:
            exe = Path(tmp) / 'test_robot_lan_ip'
            subprocess.run([*compiler, '-std=c++17', '-x', 'c++', '-', '-o', str(exe)],
                           input=driver, text=True, encoding='utf-8', check=True)
            subprocess.run([str(exe)], check=True)
