# 当前状态

核对日期 2026-12-12（Asia/Shanghai）。机器人源码为 2.6.0；知识迁移核对基线 [e6b43e7](https://github.com/cylim76/xiaozhi-esp32/commit/e6b43e76dbcae8fef761f59b0c0419360d6ca7be)。

- 已合入：热点 QR 和聊天端口 80、设置三页签、网页中文自定义唤醒、中韩唤醒选择及韩语模型/TLS 工作。云端绑定码数字播报和 LCD 板级旋转能力都可从源码确认。
- 最新基线 [GitHub Actions](https://github.com/cylim76/xiaozhi-esp32/actions/runs/48761527576) 完成，板型构建 job 跳过。历史 `2e3462a` 机器人烧录包有构建/校验记录；核对时对应公开 Release 没有附件。
- 待确认：现场板上实际刷入的 SHA、真实 LCD 型号和电气接线；没有获得当前 SHA 的全套实体结果。已核对 Wi‑Fi 组件 v3.3.3 的 10 项上限及淘汰实现；仍需用目标固件记录实际依赖版本，并用 11 个网络验证换网、淘汰与重启。
- 已知跨仓兼容缺口：机器人自动等待只接受 `CONFIRMED`、`SENT`、`FAILED` 的终态；网关还可返回 `SUPERSEDED`、`UNCONFIRMED`、`PARTIAL`。实际触发这些新终态时，机器人快速等待可能退回「已提交，尚未确认」。本次只记录，待功能任务补覆盖。
- 下一步：按 [HANDOVER](HANDOVER.md) 同步两仓，按 [TESTING](TESTING.md) 先编译指定板型，再做有授权的实体验证。专用环境发布验收另见 [CLOUD_ENVIRONMENT](CLOUD_ENVIRONMENT.md)。
