"""Exercise the real idle text path and shared JSON encoder without a cloud account."""

import os
from pathlib import Path
import shlex
import shutil
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]


def method(source, name):
    start = source.index(name)
    return source[start:source.index("\n}", start) + 2]


class WebChatTest(unittest.TestCase):
    def test_idle_text_and_error_recovery(self):
        compiler = shlex.split(os.environ.get("CXX", "c++"))
        if not compiler or not shutil.which(compiler[0]):
            self.skipTest("host C++ compiler required")
        flags = shlex.split(os.environ.get("MCP_CJSON_CFLAGS", "-I/usr/include/cjson"))
        libs = shlex.split(os.environ.get("MCP_CJSON_LIBS", "-lcjson"))
        app = (ROOT / "main/application.cc").read_text()
        protocol = (ROOT / "main/protocols/protocol.cc").read_text()
        methods = [method(protocol, "bool Protocol::SendTextInput(")]
        methods.extend(method(app, signature) for signature in (
            "void Application::SendTextInput(", "void Application::BeginTextInput(",
            "void Application::ContinueTextInput(", "bool Application::FailPendingTextInput(",
            "void Application::HandleCloudAlert(", "void Application::CheckTextInputTimeout(",
            "void Application::SetListeningMode(",
        ))
        driver = r"""
#include <cassert>
#include <string>
#include <utility>
#include <cJSON.h>
#define CONFIG_BOARD_TYPE_BREAD_COMPACT_WIFI_LCD 1
#define ESP_LOGW(...) ((void)0)
#define ESP_LOGE(...) ((void)0)
enum State { kDeviceStateIdle, kDeviceStateNotifying, kDeviceStateConnecting,
             kDeviceStateSpeaking, kDeviceStateListening };
enum ListeningMode { kListeningModeManualStop };
enum PowerSaveLevel { PERFORMANCE };
enum AbortReason { kAbortReasonNone };
namespace Lang::Sounds { const char* OGG_VIBRATION = ""; }
struct Board {
    static Board& GetInstance() { static Board board; return board; }
    void SetPowerSaveLevel(PowerSaveLevel) {}
};
struct TextChatServer {
    std::string error;
    static TextChatServer& GetInstance() { static TextChatServer web; return web; }
    void PublishMessage(std::string role, std::string text) {
        assert(role == "system"); error = text;
    }
};
struct Protocol {
    std::string session_id_ = "fixture", sent;
    bool open = false, ok = true;
    int sends = 0;
    bool IsAudioChannelOpened() { return open; }
    bool OpenAudioChannel() { return open = true; }
    void CloseAudioChannel() { open = false; }
    void SendStopListening() {}
    bool SendText(const std::string& json) { ++sends; sent = json; return ok; }
    bool SendTextInput(const std::string&);
};
struct Application {
    State state = kDeviceStateIdle;
    ListeningMode listening_mode_{};
    bool text_input_active_ = false, local_recording_ = false;
    int alerts = 0, clock_ticks_ = 0;
    Protocol* protocol_;
    State GetDeviceState() { return state; }
    bool SetDeviceState(State value) { state = value; clock_ticks_ = 0; return true; }
    void StopNotification() {}
    void AbortSpeaking(AbortReason) {}
    void Schedule(auto task) { task(); }
    void Alert(const char*, const char*, const char*, const char*) { ++alerts; }
    void SetListeningMode(ListeningMode);
    void SendTextInput(std::string);
    void BeginTextInput(std::string);
    void ContinueTextInput(std::string);
    bool FailPendingTextInput(const char*);
    void HandleCloudAlert(const std::string&, const std::string&, const std::string&);
    void CheckTextInputTimeout();
};
""" + "\n".join(methods) + r"""
int main() {
    Protocol link;
    Application app;
    app.protocol_ = &link;
    auto& error = TextChatServer::GetInstance().error;
    const std::string text = "你好 \"hi\"\n안녕";
    app.SendTextInput(text);
    assert(link.open && link.sends == 1 && app.state == kDeviceStateListening);
    auto* json = cJSON_Parse(link.sent.c_str());
    assert(json && cJSON_GetObjectItem(json, "text")->valuestring == text);
    assert(std::string(cJSON_GetObjectItem(json, "source")->valuestring) == "text");
    cJSON_Delete(json);
    app.HandleCloudAlert("ERROR", "Detect is only for wake words, do not send long texts.", "sad");
    assert(!app.text_input_active_ && app.state == kDeviceStateIdle && app.alerts == 0);
    assert(error.find("文字长度") != std::string::npos);
    app.SendTextInput("你好");
    assert(link.sends == 2);
    app.HandleCloudAlert("ERROR", "detect 仅用于唤醒词，请不要传长文本", "sad");
    assert(!app.text_input_active_ && app.state == kDeviceStateIdle);
    app.SendTextInput("再试");
    app.clock_ticks_ = 44;
    app.CheckTextInputTimeout();
    assert(app.text_input_active_ && link.open);
    app.clock_ticks_++;
    app.CheckTextInputTimeout();
    assert(!link.open && app.state == kDeviceStateIdle && error.find("超时") != std::string::npos);
    link.ok = false;
    app.SendTextInput("你好");
    assert(!app.text_input_active_ && app.state == kDeviceStateIdle);
    assert(error.find("发送失败") != std::string::npos);
    link.ok = true;
    error.clear();
    app.SetDeviceState(kDeviceStateListening);
    app.HandleCloudAlert("ERROR", "other", "sad");
    assert(app.state == kDeviceStateListening && app.alerts == 1 && error.empty());
    app.SetDeviceState(kDeviceStateIdle);
    app.SendTextInput("你好");
    app.SetDeviceState(kDeviceStateSpeaking);
    app.clock_ticks_ = 90;
    app.CheckTextInputTimeout();
    assert(app.state == kDeviceStateSpeaking && link.open && error.empty());
}
"""
        with tempfile.TemporaryDirectory() as directory:
            exe = str(Path(directory) / "web-chat")
            result = subprocess.run(
                compiler + ["-std=c++20", *flags, "-x", "c++", "-", *libs, "-o", exe],
                input=driver, text=True, capture_output=True)
            if "cJSON.h: No such file" in result.stderr or "cannot find -lcjson" in result.stderr:
                self.skipTest("requires cJSON development files")
            self.assertEqual(result.returncode, 0, result.stderr)
            subprocess.run([exe], check=True)
