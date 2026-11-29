# 贡献指南

## 开始开发

Orbite 后续只开发 Qt 版。`main` 保留历史 Electron 代码，不是 Qt 贡献的起点。

1. 从 `codex/orbite-qt` 建主题分支；提交 PR 时把 GitHub 的 base 改为 `codex/orbite-qt`，不要使用默认的 `main`。若改动依赖 [Qt 0.8 草稿 #32](https://github.com/Rseam-07/orbite/pull/32) 中尚未合入的内容，先在该 PR 核对改动范围。
2. 按 [README](README.md#构建与打包) 配置 Qt 6、CMake 和编译器。`cmake --build build --config Release --parallel` 构建，`ctest --test-dir build -C Release --output-on-failure` 跑测试。自动化用本地 ACP 测试进程，不需要 Google 账号。
3. 每个 PR 聚焦一件事。改动 ACP 或工作树时用测试进程和临时 Git 仓库验证；界面改动附截图或短录屏，并说明验证的平台和显示环境。

## 代码入口

- `src/rpc.*` 负责 stdio JSON-RPC、帧大小、请求超时与断线处理。
- `src/acp.*` 负责 Antigravity ACP 会话、模型选择、审批、流式事件与历史导入。
- `src/controller.*` 负责界面与引擎间的会话生命周期、草稿队列、目录互斥和后台作业。
- `src/profile.*` 负责本机 SQLite 资料库。Qt 版可用 `--profile <绝对路径>` 单独验证。
- `src/workspace.*` 负责 Git 工作树、审阅、补丁及应用。打包入口在 `scripts/package-macos.sh`。
- `src/window.*` 和 `src/review_panel.*` 是 Qt Widgets 界面。UI 测试通过这些正常入口操作窗口。

## 反馈问题

- 从「关于 Orbite」选中并复制构建信息。没有此菜单的旧版本，请写明版本和下载来源；自己构建的版本请附 Git 提交。
- 写明系统版本、CPU 架构（如 Mac Apple Silicon 或 Windows x64），以及 `agy --version` 的输出；若未安装 CLI，直接注明。
- 写出最短复现步骤、预期和实际结果。Linux 界面问题请注明 X11 或 Wayland；附件或会话问题请尽量用虚构内容复现。不要上传私人会话、附件、密钥、令牌或权限截图。
