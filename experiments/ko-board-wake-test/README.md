# ESP32-S3 韩语板载唤醒验证

这个独立的 ESP-IDF 应用只验证固定短语 `오픈클로`。它读取机器人原有的 16 kHz I²S 麦克风，直接在 S3 上执行量化模型，通过串口报告音量、推理计数和命中，不需要 Wi‑Fi 或喇叭。上线后的对话仍由小智的语音识别、模型和语音合成服务处理。

## 构建与安全回退

在此目录中用 ESP-IDF 6.0.1 或更新版本运行 `idf.py build`。输出为 `build/ko_board_wake_test.bin`。测试板使用 ESP32-S3 N16R8，麦克风对应 GPIO 4（WS）、GPIO 5（BCLK）、GPIO 6（DOUT），I²S 左声道。

已经是本项目 16 MB 分区布局、且当前从 `ota_0` 启动的测试板，可以只将这个应用写到 `0x20000`。这一步会临时替换该应用槽。先确认手头有原版或韩语网页测试版烧录包，以便回退。

```bat
python -m esptool --chip esp32s3 --port COM14 -b 460800 write-flash 0x20000 build\ko_board_wake_test.bin
python -m serial.tools.miniterm COM14 115200
```

看到 `LISTENING` 后，以正常音量说 `오픈클로`，每次隔几秒。串口的 `WAKE` 表示模型命中。也可以说其他短语并保持安静，观察是否出现误唤醒。`MIC` 行包括两秒内的样本数、音量和模型分数，声音活动不等同于关键词命中。

测试结束后可在主仓库中选择 `python scripts\ko_wake_test.py flash original COM14` 或 `python scripts\ko_wake_test.py flash korean COM14`，恢复对应固件。

## 模型来源

模型和音频特征参数来自 [AgentDeck 固定版本](https://github.com/puritysb/AgentDeck/tree/547bc85a585c48c65b02fd5a554c8e8e1f2345df/esp32)，按 [MIT 许可](../../main/audio/wake_words/models/LICENSE-AgentDeck.txt)分发。测试程序和中韩固件共享检测器及模型。模型文件的 SHA-256 为 `f894827bb0b7579f0b58efdf3c91a9973118480892f5d5397a18c91319c05634`。
