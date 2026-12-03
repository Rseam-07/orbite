# <img src="assets/orbit-logo.svg" alt="" width="48" height="48" align="center"> Orbite

**拯救反重力，让它像 Codex 一样好用。**

Orbite 是 Google Antigravity 的独立 Qt 桌面客户端。它用 C++ 和 Qt 6 Widgets 提供项目、会话、审批和 Git 审阅。模型和工具执行由官方 Antigravity CLI 提供。

[参与开发](CONTRIBUTING.md) · [构建与打包](#构建与打包) · [Qt 0.8 开发进度](https://github.com/Rseam-07/orbite/pull/32)

## 下载 Qt 0.8.0 Beta 2

| 平台 | 直接下载 | 怎么运行 |
| --- | --- | --- |
| Windows x64 | [便携 ZIP](https://github.com/Rseam-07/orbite/releases/download/v0.8.0-beta.2/Orbite-0.8.0-beta.2-windows-x64.zip) | 解压后运行 `Orbite.exe`。程序未签名，缺少 VC++ 运行库时见[安装说明](docs/windows-qa-readme.txt)。 |
| macOS · Apple 芯片 | [arm64 DMG](https://github.com/Rseam-07/orbite/releases/download/v0.8.0-beta.2/Orbite-0.8.0-beta.2-macOS-arm64.dmg) | 将 **Orbite.app** 拖到「应用程序」。测试包未经 Apple 公证。 |
| macOS · Intel 芯片 | [x86_64 DMG](https://github.com/Rseam-07/orbite/releases/download/v0.8.0-beta.2/Orbite-0.8.0-beta.2-macOS-x86_64.dmg) | 将 **Orbite.app** 拖到「应用程序」。测试包未经 Apple 公证。 |
| Ubuntu 24.04 x64 | [tar.gz](https://github.com/Rseam-07/orbite/releases/download/v0.8.0-beta.2/Orbite-0.8.0-beta.2-ubuntu-24.04-x64.tar.gz) | 解压后运行顶层 `./Orbite`。支持 X11 或 XWayland，见[运行依赖](docs/ubuntu-qa-readme.txt)。 |

[发布说明](https://github.com/Rseam-07/orbite/releases/tag/v0.8.0-beta.2) · [SHA256SUMS](https://github.com/Rseam-07/orbite/releases/download/v0.8.0-beta.2/SHA256SUMS) · [校验和验收指引](docs/qt-test-build-checklist.md) · [历史版本](https://github.com/Rseam-07/orbite/releases)

这是公开预发布版，以上四份安装包来自同一次 Qt 构建。仅在需要测试尚未发布的改动时，才从 [Actions](https://github.com/Rseam-07/orbite/actions/workflows/qt.yml) 下载对应运行的 Artifacts（需登录，会过期）。反馈时请附上「关于 Orbite」里的构建信息，不要只写「0.8」。

- 安装[官方 Antigravity CLI](https://antigravity.google/docs/cli-install)。Orbite 会在常见位置查找 `agy`，也可以在「设置」指定路径。
- 打开一个项目并发送消息。引擎通过 `agy acp --sandbox` 运行。需要登录时按应用提示进入官方 Google 登录流程，也可以先在终端运行 `agy` 登录。干净环境的首次 Google 登录尚未完成发布验收。
- `⌘N` 新建会话，`⌘K` 搜索项目和会话，`⌘↩` 发送或补充，`⇧⌘R` 切换审阅。

## 使用

工作台以项目磁贴和最近会话为入口。把一个本地文件夹拖到工作台即可打开项目；拖到会话输入区则会作为附件。新会话使用居中的输入区，工作时可展开右侧审阅。外观支持暖纸、夜蓝与跟随系统。引擎公布的思考强度会显示为可调整的档位。

**管理会话。** 侧栏按项目组织会话，支持搜索正文、重命名、置顶和归档。只有正文匹配时，按回车打开唯一结果会跳到最近一条匹配的消息；点「回到最新」返回会话末尾。右键回复可复制它的原始 Markdown，保留代码围栏、列表和链接。Qt 开发版也可在已发送的提问或补充正文上点右键，选择「复制我的消息」，保留原始文字，不带附件。恢复已有本地正文的会话时，可用的 ACP 免重放续接会跳过重复历史。可从「项目」导入属于当前目录的 Antigravity CLI 会话，连接后读取服务端提供的历史。SQLite 保存对话、草稿、附件选择和队列。本地保存失败时，可在输入区重试，无需改写草稿，也不会发送消息。退出时会关闭任务进程，下次打开可以恢复会话。中断的回合会标明结果未确认。

**导出会话正文（Qt 开发版）。** 等当前回合结束后，从「项目 → 导出当前会话正文…」保存为 Markdown（默认）或 UTF-8 文本（.txt）。Markdown 保留原有代码围栏；TXT 适合用记事本打开，也不会改写消息正文。导出不包含草稿、排队消息、附件内容或工具日志，也不能用来恢复会话。文件仍可能包含对话里写过的私人内容，分享前请先检查。公开 Beta 2 不包含这里所述的 TXT 选项。

**并行与排队。** 独立目录可以同时跑任务。重叠目录同一时间只运行一个回合。运行时可以补充纯文字，也可以把下一条文字及附件放入会话队列。在队列里点「预览」可查看正文和附件，不会发送或暂停消息。本轮正常完成时会运行显式排队的消息。停止、断线或退出后，未送出的排队消息可以从界面手动运行或取回。

**附件。** 可拖入文件和文件夹，通过按钮选取，或粘贴剪贴板中的截图。发送前可在输入框查看、替换或移除；Qt 开发版可从附件菜单复制原始路径，不读取或发送附件。发送后可从消息打开本轮副本目录（若副本仍在），不会重新读取原件。附件会复制到任务目录下的 `.orbit-attachments`，每次最多 16 项、64 MiB 和 1,000 个条目，跳过符号链接、版本库和常见凭据文件。建议将 `/.orbit-attachments/` 加入仓库根目录的 `.gitignore`，或仅在本地加入 Git 的 `info/exclude`。如果 Git 仍能看到本轮副本，发送时 Orbite 会提示检查提交内容，不自动更改仓库规则。忽略规则不影响已经跟踪的文件。支持图像输入的引擎会直接接收大小合适的 PNG、JPEG 和 WebP。

**工作树与审阅。** 建连前勾选「独立工作树」可从 Git 项目的当前提交创建会话分支。审阅可查看 Git 工作区状态、会话工具报告的文件变化、计划和操作状态。可按文件名或路径筛选变更，在筛选框按 ↑ / ↓ 切换文件，按 Enter 查看差异。工作区差异支持引用文件行、导出补丁或确认后应用到原项目。补丁包含未忽略的新文件和二进制变更。应用前会检查补丁以及受影响文件的本地改动，结果保存在目标工作区，由用户审阅和提交。工作树可以在文件管理器中打开。

**Computer Use。** 在「扩展」检测已安装的 [Cua Driver](https://cua.ai/docs/cua-driver/quickstart)，先确认 Cua Driver 桌面服务已经运行，再检测 MCP 工具。桌面服务未运行或状态不明时，不会启动 MCP 探测；检测不请求系统授权。macOS 的授权与驱动官方自测需要单独操作。需要在会话菜单单独启用，再恢复或连接会话。诊断和会话都只连接驱动报告的本机地址，不会另起一套桌面服务。若地址不可用，可以在会话菜单关闭 Computer Use，再继续普通对话。此扩展仍为实验功能，不代表三个平台都通过了真实桌面操作验收。兼容驱动可在检测后填入只读联调指令。 [Computer Use 真机验收清单](docs/qt-computer-use-acceptance.md)分别记录本机检测、只读会话联调和实际桌面操作。

## 迁移 0.7 的资料

Qt 版使用独立的 SQLite 资料库。原 0.7 客户端仍可通过 Git 历史构建。可在 0.7 的开发者工具控制台运行 `copy(localStorage.getItem('orbit02-local'))`，将复制的内容保存为 JSON，再通过「项目 → 导入 Orbite 0.7 资料」导入。首次使用旧项目时，用「打开项目」选择导入前的原目录，也可以在会话的连接提示里点「确认原目录」。如果项目已经搬走，本地对话仍可查看，但打开新目录不会把旧会话迁过去。原工作树记录经项目校验后可接续使用。

## 构建与打包

需要 CMake 3.21.1+、C++20 编译器和 Qt 6.8+（Widgets、Concurrent、Sql 与 SQLite 驱动，测试还需要 Qt Test）。

```sh
cmake -S . -B build -DCMAKE_PREFIX_PATH="/path/to/Qt/6.8.3/macos" -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel
ctest --test-dir build --output-on-failure
open build/Orbite.app
scripts/package-macos.sh "/path/to/Qt/6.8.3/macos" build dist
```

打包脚本用 `macdeployqt` 收集运行库，检查 Cocoa 和 SQLite 插件，输出带架构名的 DMG 与 SHA-256 文件。提供 `ORBITE_SIGN_IDENTITY` 和 `ORBITE_NOTARY_PROFILE` 可走 Developer ID 签名与公证流程。GitHub Actions 分别配置了 Apple Silicon 和 Intel 构建。配置 CMake 时传入 `-DCMAKE_OSX_ARCHITECTURES="arm64;x86_64"` 可构建通用包。

开发测试用独立目录和 ACP 子进程，覆盖协议、存储、Git 和 Qt 窗口交互。功能边界见[对照与后续](对照与后续.md)。开发说明见[贡献指南](CONTRIBUTING.md)。

Orbite 使用 [MIT 许可证](LICENSE)。打包附带 Qt Base 许可文本与对应源码链接。
