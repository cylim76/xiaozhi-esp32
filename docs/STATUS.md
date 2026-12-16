# 当前状态

核对日期 2026-12-14（Asia/Shanghai）。机器人源码为 2.6.0，本轮功能提交为 [0c75f09](https://github.com/cylim76/xiaozhi-esp32/commit/0c75f09)。先前的知识迁移核对基线为 [e6b43e7](https://github.com/cylim76/xiaozhi-esp32/commit/e6b43e76dbcae8fef761f59b0c0419360d6ca7be)。

- 已合入：热点 QR 和聊天端口 80、设置三页签、网页中文自定义唤醒、中韩唤醒选择及韩语模型/TLS 工作。云端绑定码数字播报和 LCD 板级旋转能力都可从源码确认。
- 屏幕旋转可在 LCD 面包板版网页「设置 → 显示」保存，四档即时应用并在重启时恢复。适用于显示偏移为 0 的屏幕配置。四个方向的实体画面和配网二维码待现场验证。
- 韩语设置支持在线发音试听、在板上独立录三遍、试说后保存、自动填词和取消在线生成。模型服务提供配对后的试听接口，取消每小时次数上限。操作见 [韩语唤醒](korean-wake-test.md)。
- 12 月 11 日已构建并烧录 ESP32-S3 N16R8、ST7789 240×320 的四键双语固件。应用镜像 SHA-256 为 `87309d968fea844749f01743aa866c50982a45508cace5c07122daaefc2f9bb5`。核对了写入校验、启动及内置 `오픈클로` 命中。新版手机试听及真人完成本地校准仍待现场确认。
- 先前知识迁移基线的 [GitHub Actions](https://github.com/cylim76/xiaozhi-esp32/actions/runs/48761527576) 完成，板型构建 job 跳过。历史 `2e3462a` 机器人烧录包有构建和校验记录，核对时对应公开 Release 没有附件。
- 待确认的现场项目包括其他板的应用镜像 SHA、实际 LCD 型号、电气接线及完整回归结果。已核对 Wi‑Fi 组件 v3.3.3 的 10 项上限及淘汰实现。仍需用目标固件记录实际依赖版本，并用 11 个网络验证换网、淘汰与重启。
- 已知跨仓兼容缺口：机器人自动等待只接受 `CONFIRMED`、`SENT`、`FAILED` 的终态；网关还可返回 `SUPERSEDED`、`UNCONFIRMED`、`PARTIAL`。实际触发这些新终态时，机器人快速等待可能退回「已提交，尚未确认」。本次只记录，待功能任务补覆盖。
- 下一步：按 [HANDOVER](HANDOVER.md) 同步两仓，按 [TESTING](TESTING.md) 先编译指定板型，再做有授权的实体验证。专用环境发布验收另见 [CLOUD_ENVIRONMENT](CLOUD_ENVIRONMENT.md)。
