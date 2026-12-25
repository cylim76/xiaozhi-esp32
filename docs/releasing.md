# 小智固件发布

## 平时编译

在项目根目录激活 ESP-IDF 6.1，执行 `python scripts/build.py bread-compact-wifi-lcd --zip`。[唯一预设](../main/boards/bread-compact-wifi-lcd/config.json)为四键中韩双语触控版。板型名与具体固件名用途不同，OTA 使用原四键触控版标识。接线与升级前检查见[固件说明](../firmware/README.md)。

- [Build Boards](../.github/workflows/build.yml) 只为本机器人生成临时测试件，保留 3 天。手动运行时也只构建这一版。
- [Release Firmware](../.github/workflows/release.yml) 由人手动触发，使用相同预设。普通推送、合并和测试不会创建 Release。
- 其他开发板仍在源码目录中。需要研究上游板型时，`python scripts/build.py --list-boards` 列出支持范围。ESP-IDF 6.1 下可将变更路径逐行传给 `python scripts/build.py all --select-changed` 检查上游矩阵，该选项不参与本仓库 Actions 或发布。

## 正式发布

1. 仅在取得本次发布授权并完成实机验收后操作。核对根目录 `CMakeLists.txt` 的 `PROJECT_VER`，已公开的同版本不能覆盖。
2. 在 GitHub 的 Actions → Release Firmware → Run workflow 选择默认分支，核对分支最新提交。只准备草稿时，关闭 **Publish as the latest release**。勾选会公开发布。草稿也会上传文件。
3. 工作流固定源码提交。准备阶段要求 LCD 机器人恰有一个预设，编译阶段使用 ESP-IDF 6.1。上传前校验 ZIP 成员、应用版本、芯片、项目名和 SDK。输出一个固件包 `v<版本>_bread-compact-wifi-lcd-zh-ko-wake-buttons-touch.zip`、`release-manifest.json` 和 `SHA256SUMS`。
4. 工作流核对上传的附件名称、大小和 GitHub 提供的 SHA-256。完成后核对下载链接和校验值，再更新[固件说明](../firmware/README.md)。发布不修改 OTA 服务或对象存储。

构建失败可重跑失败任务。上传失败时先确认草稿、标签与源提交一致。禁止移动已有标签或覆盖公开版本。脚本入口为 [publish_firmware.py](../scripts/publish_firmware.py)。
