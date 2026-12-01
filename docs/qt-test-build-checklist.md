# Qt 测试包验收

针对 `0.8.0-beta.2` 的 Windows、Ubuntu 和 macOS 测试包。它们不是 GitHub Releases 上的公开版本。以下检查只需要空项目和测试资料，不用动现有会话或开启系统权限。

## 先确认是同一份构建

1. 登录 GitHub，从同一个 [Qt Actions 运行](https://github.com/Rseam-07/orbite/actions/workflows/qt.yml) 下载对应包。先解开 GitHub Artifacts 外层压缩包，再按同目录的 `.sha256` 文件验证真正的 ZIP、tar.gz 或 DMG。校验的是内层包，不是 GitHub 的外层 ZIP。
2. 运行程序的 `--build-info`，或在「关于 Orbite」复制构建信息。核对运行 ID 和尝试次数；源码 SHA 对应同次运行的 `Qt-release-rehearsal-manifest` 里的 `checked_out_source`，在 PR 测试中可与分支头不同。`--build-info` 不创建资料库。若从终端验证，请在图形桌面中运行。

## 启动时隔离测试资料

- **Windows x64**：整包解压；不要只取 `Orbite.exe`。如果要同时打开测试项目，可在命令末尾加上项目目录（含空格时要加引号）。在外层解包目录用 `Get-FileHash -Algorithm SHA256 .\Orbite-0.8.0-beta.2-windows-x64.zip` 核对校验文件。进入内层解压目录，在 PowerShell 运行 `.\Orbite.exe --build-info`，另用 `.\Orbite.exe --profile (Join-Path $env:TEMP ('Orbite-QA-' + [guid]::NewGuid().ToString('N')))` 启动。未安装运行库时参见 [Windows 安装说明](windows-qa-readme.txt)。
- **Ubuntu 24.04 x64**：参见 [Ubuntu 解包、校验和依赖步骤](ubuntu-qa-readme.txt)。使用顶层 `./Orbite --build-info`；用 `./Orbite --profile "$(mktemp -d)"` 启动。记录是 X11 还是 Wayland + XWayland（有 `DISPLAY`）；不把后者写成原生 Wayland。
- **macOS**：根据「关于本机」选 arm64（Apple Silicon）或 x86_64（Intel）。用 `shasum -a 256 -c Orbite-0.8.0-beta.2-macOS-arm64.dmg.sha256` 校验（Intel 改架构名）。挂载 DMG 后，以其中 `Orbite.app/Contents/MacOS/Orbite` 的实际路径运行 `--build-info`，另以同一二进制运行 `--profile "$(mktemp -d)"`。包没有正式 Developer ID 公证；如果系统拦截，请记录原文，不要关闭系统保护，也不用覆盖已装的版本。

记下启动命令生成的资料路径。测试重启恢复时传入同一个路径，不要再生成新的临时目录。`--profile` 隔离的是 Orbite 本地资料，不会清除或隔离 Antigravity CLI 的登录状态。

## 五分钟验收

1. **不登录也能做**：打开一个空测试目录，新建会话。输入一行测试草稿、拖入普通文本文件和一个小文件夹，但不要发送。切到另一个会话再回来，确认草稿和附件没有串；退出重启同一测试资料库再确认一次。保留测试附件原文件直到结束。
2. **有官方 CLI 时**：记下 `agy --version`，用「连接」按官方流程登录后发送一条不涉及敏感内容的短消息，检查界面收到完整回复。若 CLI 事先已登录，标记为「复用登录」，不要标记「首次 Google 登录已通过」。首次登录应在专用测试环境单独验收，不必退出常用账号。
3. **失败就保留最短证据**：记下系统版本、架构、构建提交、卡在校验／启动／连接／回复哪一步、以及完整错误。用虚构内容复现，不附私人会话、附件、登录令牌或权限截图。按[反馈指引](../CONTRIBUTING.md#反馈问题)提交。

CI 的构建、启动和模拟引擎通过，不等于消费版 Windows 干净安装、首次真实登录、macOS 公证或真实 Computer Use 已验收。Computer Use 不在这份快速验收清单中。
