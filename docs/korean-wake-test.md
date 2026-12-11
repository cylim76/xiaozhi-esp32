# 韩语网页唤醒测试

在仓库根目录运行，建议使用桌面 Chrome 和电脑麦克风或带麦克风的蓝牙耳机。

```bat
python scripts\ko_wake_test.py web
```

打开 [本机测试页](http://localhost:8765/)。输入韩文名字，点击 `말해 보기` 试说三次，例如 `안녕 보리`。至少识别一次后可点击 `저장` 保存到当前浏览器。点击 `마이크 켜기`，说出唤醒词，听到提示后问 `이름이 뭐야?`（你叫什么）或 `지금 몇 시야?`（现在几点）。点击 `정지` 可停止识别和播放。

测试页使用浏览器的韩语语音转写匹配呼叫词，再用浏览器合成语音回复预设问题。转写可能需要访问浏览器厂商的在线服务。它适合测试名字是否容易听懂和网页交互流程。S3 原生韩语关键词模型、KO5 模型生成、日常 AI 对话均需后续实现。

首次使用时，如果浏览器正在下载语音识别模型，等下载完成后再说一遍。试说已结束时，重新点击 `말해 보기`。

## 构建和烧录

在已激活 ESP-IDF 的命令行运行。原版和韩语测试版使用相同的 N16R8 和 ST7789 240×320 板型，各自生成独立烧录包。

```bat
python scripts\ko_wake_test.py build original
python scripts\ko_wake_test.py build korean
```

烧录包位于项目外层的 `firmware\ko-wake-test` 目录。选择其中一个版本和目标 COM 口，脚本会用该版本归档中的地址和文件烧录。

```bat
python scripts\ko_wake_test.py flash original COM14
python scripts\ko_wake_test.py flash korean COM15
```

韩语测试固件使用韩语设备界面，并在现有聊天服务上提供 `/ko-wake-test`。ESP32 由局域网 HTTP 直接打开时，浏览器可能限制麦克风。当前用本机 `localhost` 测试，或通过 HTTPS 访问该路由。韩语测试固件的物理唤醒仍用当前的板载引擎和词。
