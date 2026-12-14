# Codex Cloud 专用开发环境

建议名称 **Xiaozhi-Lightctl-ESP32**，供项目所有者本人使用。关联 `cylim76/xiaozhi-esp32` 和 `cylim76/lightctl-esp32` 的 `main`，两个 checkout 使用不同目录。把各 repo 的源码从 GitHub 恢复，把 SDK 和缓存放在被所选环境允许保留的位置。普通会话的 checkout 和产物可能是临时的；发布后以新任务实际看到的快照和工具路径为准。

## 工具与网络

| 用途 | 选择 |
|---|---|
| 机器人 | ESP32-S3，ESP-IDF `release/v6.1`；下方初始锁定官方分支快照 `f055aa2808c74600d73215977dc53365f2b4010d`，已核对远端引用，首次构建验证待做 |
| 网关 | ESP32-C6，ESP-IDF 官方 `v5.5.4`；Zigbee 2.0.5、mDNS 1.14.1 |
| Linux 宿主机 | Git ≥ 2.31、Bash、Python 3.12（含 venv/pip）、CMake、Ninja、编译基础工具、Node.js 22。后两种语言版本与网关 CI 一致；编译器由各 IDF 工具链管理 |
| Windows | 安装两个 SDK 并使用各自的 Espressif 终端。用 [机器人命令](DEVELOPMENT.md) 或 [网关脚本](https://github.com/cylim76/lightctl-esp32/blob/main/docs/guides/BUILD.md)，串口工具留在本地 |

需要 HTTPS Git 访问两个项目和 Espressif SDK/其子模块，依赖工具下载用 Espressif 官方分发、ESP Component Registry 和 Python 包源。设受限网络时，从已审查的官方 URL 和平台软件包预设开始，只按真实错误增加所需下载主机及重定向域名；保持 TLS 检查。普通构建不需要访问生产智能体、模型配对端点、现场 Wi‑Fi、串口或局域网控制 API，也不需要暴露 HTTP 入站端口。通过 GitHub 连接器和环境设置管理认证。

## Install script（Linux）

下面可复制到环境设置的 Bash Install script。所选环境需先提供 OS 级工具；Debian 系依赖可用其批准的包管理器安装 `git python3 python3-venv cmake ninja-build build-essential flex bison gperf ccache libffi-dev libssl-dev dfu-util`，Node.js 22 用环境已有版本或批准的安装渠道。运行机器人 MCP C++ 宿主测试时还需要 `g++ libcjson-dev libmbedtls-dev`；见 [MCP 工作流](../.github/workflows/test-mcp.yml)。保持平台已配置的代理和 CA。设置 `PROJECT_SDK_ROOT` 指向可由本人写入、可随环境保留的缓存目录，例：项目工作区下 `.project-sdk`；不要放进任何 Git checkout。脚本默认采用当前工作目录下的 `.project-sdk`。

~~~bash
#!/usr/bin/env bash
set -euo pipefail
for executable in git python3 cmake ninja node flex bison gperf; do
    command -v "$executable" >/dev/null || {
        printf 'Missing host tool: %s\n' "$executable" >&2
        exit 1
    }
done
root="$PWD/.project-sdk"
if [[ -n "${PROJECT_SDK_ROOT:-}" ]]; then
    root="$PROJECT_SDK_ROOT"
fi
mkdir -p "$root"
root="$(cd "$root" && pwd)"
sdk_url=https://github.com/espressif/esp-idf.git

install_sdk() (
    local name="$1" ref="$2" target="$3"
    local sdk="$root/$name"
    local marker="$root/$name-$target.installed"
    export IDF_TOOLS_PATH="$root/tools-$name"
    mkdir -p "$sdk"

    if [[ ! -d "$sdk/.git" ]]; then
        if [[ -n "$(ls -A "$sdk")" ]]; then
            printf 'Refusing nonempty SDK directory: %s\n' "$sdk" >&2
            return 1
        fi
        git -C "$sdk" init -q
        git -C "$sdk" remote add origin "$sdk_url"
    fi
    [[ "$(git -C "$sdk" remote get-url origin)" == "$sdk_url" ]]
    [[ -z "$(git -C "$sdk" status --porcelain --untracked-files=no)" ]] || {
        printf 'Preserve SDK edits: %s\n' "$sdk" >&2
        return 1
    }
    local sha
    sha="$(git -C "$sdk" rev-parse --verify -q 'HEAD^{commit}' || true)"
    if [[ -n "$sha" && -f "$marker" && "$(cat "$marker")" == "$ref $sha" ]] &&
       (source "$sdk/export.sh" >/dev/null && idf.py --version); then
        return 0
    fi

    git -C "$sdk" fetch --depth=1 origin "$ref"
    git -C "$sdk" checkout --detach FETCH_HEAD
    git -C "$sdk" submodule update --init --recursive --depth=1
    "$sdk/install.sh" "$target"
    (source "$sdk/export.sh" >/dev/null && idf.py --version)
    sha="$(git -C "$sdk" rev-parse HEAD)"
    printf '%s %s\n' "$ref" "$sha" > "$marker.tmp"
    mv -- "$marker.tmp" "$marker"
)

install_sdk idf-s3 f055aa2808c74600d73215977dc53365f2b4010d esp32s3
install_sdk idf-c6 refs/tags/v5.5.4 esp32c6
~~~

各用一个终端激活 SDK：先把 `PROJECT_SDK_ROOT` 设为安装时同一路径，机器人执行 `export IDF_TOOLS_PATH="$PROJECT_SDK_ROOT/tools-idf-s3"; source "$PROJECT_SDK_ROOT/idf-s3/export.sh"`；网关将两处 `idf-s3` 换为 `idf-c6`。分别确认 `idf.py --version` 和 SDK 的 `git rev-parse HEAD`。同一 Shell 不混用。缓存按 SDK SHA、芯片、板型/变体及锁文件区分；明显不兼容时选新构建目录，不删除用户工作树。更新时先审阅官方 ref 和安全修复，更新精确锁定和文档、用新缓存路径验证，并保留旧环境供回退。工具已就绪时，普通启动跳过 SDK 重装。

## 新会话安全同步与依赖检查（Linux）

从包含两个 checkout 的父目录执行；也可分别通过前两个参数传入路径。始终读取两个远端的 main，只有本地当前分支是干净且未分叉的 main 时才快进。工作树和独立分支均保留。比较本地 main 与刚抓取的提交，提示依赖变动；依赖是否需要重装还需核对当前激活的 SDK、该构建目录及 Component Manager 的解析结果。Windows 直接按相同判断逐库运行 Git；无 Bash 时可用 Git for Windows 或 WSL，Windows IDF 仍留在对应终端。

~~~bash
#!/usr/bin/env bash
set -euo pipefail
robot="${1:-xiaozhi-esp32}"
gateway="${2:-lightctl-esp32}"

check_repo() (
    local dir="$1" repo="$2" origin
    printf '\n== %s ==\n' "$repo"
    origin="$(git -C "$dir" config --local --get remote.origin.url)" || return 1
    case "$origin" in
        "https://github.com/$repo"|"https://github.com/$repo.git"|"git@github.com:$repo.git") ;;
        *) printf 'STOP: unexpected origin for %s\n' "$repo" >&2; return 1 ;;
    esac
    local state branch remote local_main head
    state="$(git -C "$dir" status --porcelain)" || return 1
    branch="$(git -C "$dir" symbolic-ref -q --short HEAD || true)"
    head="$(git -C "$dir" rev-parse HEAD)" || return 1
    git -C "$dir" fetch --no-tags origin refs/heads/main || return 1
    remote="$(git -C "$dir" rev-parse FETCH_HEAD)" || return 1
    local_main="$(git -C "$dir" rev-parse --verify -q refs/heads/main || true)"
    printf 'current=%s HEAD=%s local_main=%s remote_main=%s\n' "$branch" "$head" "$local_main" "$remote"
    if [[ -n "$local_main" ]]; then
        # Display only filenames, never local config contents.
        git -C "$dir" diff --name-only "$local_main" "$remote" -- \
            ':(glob)**/idf_component.yml' ':(glob)**/dependencies.lock' \
            ':(glob)**/sdkconfig*' ':(glob)**/CMakeLists.txt' \
            ':(glob)**/*requirements*.txt' ':(glob)**/config*.json' \
            .github/workflows scripts/build.py || return 1
    fi
    local unmerged
    unmerged="$(git -C "$dir" ls-files --unmerged)" || return 1
    if [[ -n "$state" || "$branch" != main || -n "$unmerged" ]]; then
        printf 'HOLD: dirty tree, conflict, detached HEAD or non-main branch\n'
        return 1
    fi
    local action
    for action in MERGE_HEAD CHERRY_PICK_HEAD REVERT_HEAD rebase-apply rebase-merge sequencer; do
        if [[ -e "$(git -C "$dir" rev-parse --path-format=absolute --git-path "$action")" ]]; then
            printf 'HOLD: Git operation in progress (%s)\n' "$action"
            return 1
        fi
    done
    [[ "$head" == "$remote" ]] && return 0
    if git -C "$dir" merge-base --is-ancestor "$head" "$remote"; then
        state="$(git -C "$dir" status --porcelain)" || return 1
        [[ -z "$state" && "$(git -C "$dir" symbolic-ref -q --short HEAD)" == main ]] || return 1
        [[ "$(git -C "$dir" rev-parse HEAD)" == "$head" ]] || return 1
        git -C "$dir" merge --ff-only "$remote"
    elif git -C "$dir" merge-base --is-ancestor "$remote" "$head"; then
        printf 'HOLD: local main has commits to preserve\n'
        return 1
    else
        printf 'HOLD: divergent, shallow or unrelated history; inspect before syncing\n'
        return 1
    fi
)

result=0
check_repo "$robot" cylim76/xiaozhi-esp32 || result=1
check_repo "$gateway" cylim76/lightctl-esp32 || result=1
exit "$result"
~~~

每次执行后报告两仓状态、远端 SHA、同步/跳过原因及依赖变化。仅按任务需要编译或运行测试。SDK 和目标不变时复用构建目录；组件变动时由做该构建的 IDF 检查锁文件并只拉缺失组件。GitHub 的 [机器人 CI](../.github/workflows/build.yml) 与 [网关 CI](https://github.com/cylim76/lightctl-esp32/blob/main/.github/workflows/quality.yml) 持续检查提交；没有为私人设备设置后台推送、定时部署或自动升级。

## 专用环境设置提示（可直接复制）

> 创建本人专用 Codex Cloud 环境 Xiaozhi-Lightctl-ESP32。将 cylim76/xiaozhi-esp32 和 cylim76/lightctl-esp32 的 main 加入两个独立路径。读取 xiaozhi-esp32 的 docs/CLOUD_ENVIRONMENT.md，按其 Install script 安装两个独立 SDK 缓存，保存下列 Start skill。保持网络为所需仓库和官方依赖下载最小集合；任何额外域名先核对。配置中无需录入设备凭据。设置阶段只配置环境和缓存，不修改项目仓库。展示当前 draft、两个 checkout 和 SDK SHA。若 UI 需要，等所有者点 Save draft / Publish 后再从已发布版本创建普通任务验证。

### Start skill（可直接复制）

> 开始时检查两个 checkout 的 origin、当前分支、工作树和远端 main。执行本仓 docs/CLOUD_ENVIRONMENT.md 的快进脚本，保留脏树、独立分支、本地提交和进行中的 Git 操作。依次读取各仓 AGENTS.md、README.md、docs/STATUS.md、docs/HANDOVER.md、docs/INDEX.md 后，仅按本任务继续读取。比较 Git 依赖配置和实际 SDK SHA；工具可用时跳过安装，只为缺失或明确更新的依赖补装，并使用对应 SDK/target 及已有有效缓存。验证适用的主机测试和增量构建，区分模拟与实机。任何推送、固件发布、生产部署或硬件操作都要有当前任务授权。

### 独立验收提示（可直接复制）

> 这是全新普通任务，仅使用环境配置、两个 GitHub 仓及其文档。报告两个 origin、本地与远端 main SHA、工作树状态、SDK 路径与精确版本。用临时 clone 与本地测试远端（测试用 clone 通过本地 Git URL rewrite 访问测试远端，保留原始 origin 标识）验证首次快进、重复无变化、脏树/独立分支/领先/分叉保护和依赖变更提示；不要动实际工作区已有分支。执行安装脚本两次，核对第二次能复用已安装 SDK。执行机器人主机测试与 bread-compact-wifi-lcd 构建，以及网关源码检查、Stage 5/FULL 构建；记录测试结果和耗时。用仅来自仓库的说明讲清热点配网、云端绑定码、网关授权和队列语义，并指出须上板验证的事项。不要改、发、烧录或部署。

用户界面：在同一工作区 `Settings → Codex Cloud → Environments` 新建或进入环境设置会话（若提供 `Promote`，先审阅正在运行环境的设置）。填写或保存草稿、关联两个仓库与安装/启动说明，准备完成后选择 `Publish`，从已发布版本新开一个普通任务。手机、家庭与公司电脑选同一已发布环境和 GitHub 分支；独立任务用各自分支。需要 USB 串口、物理无线、屏幕和喇叭时在实体电脑操作，云端只交付按 SHA 识别的构建说明或制品。

本轮环境仍为未发布状态：原默认工作区主机启动失败，未能查本地修改、实际安装、运行脚本或新开已发布环境验收。现有源码、远端提交及 CI 的核对记录见两仓 STATUS。
