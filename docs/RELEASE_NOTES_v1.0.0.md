# FuyuKit v1.0.0 Release Notes | 首个独立正式版发布说明

## English

Welcome to **FuyuKit v1.0.0**, the first standalone release of FuyuKit (a native C++20 & Rust Windows desktop productivity suite derived from Tools3000, licensed under GPL-3.0).

### Highlights
- **Built-in Multi-Segment Download Manager**: Native multi-connection resumable downloader powered by a Rust engine, with Chrome / Edge / Firefox browser download takeover, category routing, inline segmented progress, task checksum verification (MD5 / SHA-1 / SHA-256), and clean light/dark glass UI.
- **Download Manager + App Uninstaller Install Monitor Integration**: Completed `.exe` / `.msi` installers prompt for one-click "Track & Install", recording file, registry, service, and scheduled task changes along with download source domain and link for cleaner future removal.
- **Unified 7-Accent Liquid Glass Theme System**: Consistent light and dark glass materials, ambient gradients, and cross-window accent color mapping across the main window, Clipboard History, Quick Search, Tray, Task Manager, App Uninstaller, and Download Manager.
- **Native Desktop Productivity Suite**:
  - Instant NTFS file search (`Alt+Space`) with on-demand indexing service;
  - Native Rust/Slint Clipboard History (`Alt+V`) with hardware-adaptive loading;
  - Screenshot, pin-to-screen, scrolling capture, offline OCR, and screen recording studio;
  - QuickLook spacebar preview, Picasa-style fast image viewer, Mouse Gestures, Hot Corners, Text Expander, Window Management, File Locksmith, Taskbar customization, Keycast, and Spotlight.

### Download & Installation
- **Installer (`FuyuKit-v1.0.0-Setup.exe`)**: Standard Windows x64 installer with optional auto-start and Start Menu shortcuts.
- **Portable (`FuyuKit-v1.0.0-win-x64-portable.zip`)**: Extract anywhere and run `FuyuKit.exe` directly with zero installer footprint.

---

## 简体中文

欢迎使用 **FuyuKit v1.0.0**。这是 **FuyuKit** 的首个独立正式版本（基于 Tools3000 派生，采用原生 C++20 与 Rust 构建的 Windows 桌面效率套件，遵循 GPL-3.0 开源协议）。

### 核心亮点
- **内置多线程下载管理器与浏览器接管**：搭载 Rust 多分段断点续传引擎，原生支持 Chrome / Edge / Firefox 浏览器下载接管、文件自动分类、横向分类筛选、内联分段进度条与文件哈希校验（MD5 / SHA-1 / SHA-256），支持缺失文件提示与保存目录自动回退打开。
- **下载管理器 × 软件卸载器安装追踪联动**：安装包（`.exe` / `.msi`）下载完成后自动提示一键「追踪并安装」，历史安装包悬停亦可快速发起零驱动安装监控，并自动关联记录下载来源域名与链接，方便日后深度清理残留。
- **全 7 套主题强调色与通透液态玻璃统一视觉**：统一深色/浅色模式下的玻璃材质、斜向画布微渐变与跨端配色映射，覆盖主设置窗、剪贴板历史、快速搜索、托盘、任务管理器、软件卸载器与下载管理器。
- **一站式原生 Windows 桌面效率套件**：
  - 毫秒级 NTFS 文件检索（`Alt+Space`，按需启动检索服务，零空闲占用）；
  - 原生 Rust/Slint 剪贴板历史（`Alt+V`），自适应硬件加速与极低内存；
  - 截图、贴图、长截图、离线 OCR 文字识别与录屏标注；
  - 空格快速预览（QuickLook）、独立极速看图器、鼠标手势、屏幕触发角、文本扩展器、窗口分屏、文件占用解锁、任务栏美化、按键回显与聚光灯演示。

### 下载与安装
- **标准安装包（`FuyuKit-v1.0.0-Setup.exe`）**：标准 Windows x64 安装向导，支持覆盖升级与开机自启配置。
- **绿色便携包（`FuyuKit-v1.0.0-win-x64-portable.zip`）**：解压后直接运行 `FuyuKit.exe`，所有配置独立保存于程序目录。

### SHA-256 校验值

| 文件名 | SHA-256 |
| :--- | :--- |
| `FuyuKit-v1.0.0-Setup.exe` | `b7c6d3e577751f966394065fd61c49bb06669f11fe6d99ca7b4fec1d0aaaf031` |
| `FuyuKit-v1.0.0-win-x64-portable.zip` | `86c260b1833c8b5522a4f98e83a2d4534a241a9dcb75a1fb32618646aab10e8e` |

```powershell
Get-FileHash .\FuyuKit-v1.0.0-Setup.exe -Algorithm SHA256
```
