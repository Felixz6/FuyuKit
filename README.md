<div align="center">

<img src="ui/public/Logo.png" alt="FuyuKit" width="96" height="96" />

# FuyuKit

**Apple Liquid Glass 视觉与动效定制版 Windows 原生多合一桌面效率工具箱**

[![CI](https://img.shields.io/github/actions/workflow/status/Felixz6/FuyuKit/ci.yml?branch=main&style=flat-square&label=CI)](https://github.com/Felixz6/FuyuKit/actions/workflows/ci.yml)
[![Platform](https://img.shields.io/badge/Windows-10%20%2F%2011%20%2F%20Server-0F172A?style=flat-square)](#快速开始与源码构建)
[![Arch](https://img.shields.io/badge/Arch-x64%20%7C%20ARM64-334155?style=flat-square)](#快速开始与源码构建)
[![License](https://img.shields.io/badge/License-GPL--3.0-10B981?style=flat-square)](LICENSE)

[定制亮点](#定制亮点) · [核心能力一览](#核心能力一览) · [技术架构](#技术架构) · [快速开始与源码构建](#快速开始与源码构建) · [上游致谢与协议](#上游致谢与开源协议)

</div>

---

**FuyuKit** 是基于开源项目 [Tools3000](https://github.com/yuan278501381/Tools3000) 深度演进的 Windows 原生桌面效率套件。在保留底层 C++20 + Rust 极轻微内核与毫秒级响应的基础上，全面重构了 **Apple Liquid Glass 液态玻璃视觉体系**、**冬川粉蓝 (`Fuyukawa`) 专属主题**、**星尘彗星鼠标手势**、**原生 Rust/Slint 剪贴板侧翼布局**、**液态玻璃任务管理器**、**软件卸载器（含零驱动混合安装追踪）** 以及 **折射水晶棱镜品牌图标**。

---

## 定制亮点

### 1. Apple Liquid Glass 与冬川粉蓝 (`Fuyukawa`) 视觉体系
- 全界面采用半透明液态玻璃画布、斜向折光高光边与高不透明度磨砂弹窗，兼顾通透质感与文字清晰度。
- 新增 **冬川粉蓝 (`fuyukawa`)** 动态主题色预设，贯通全部 16 套语言包、设置主窗口、托盘控制舱、剪贴板、搜索与截图确认工具栏。
- 引入 **Lens 果冻弹簧动效** 与基于 CSS `@property` 的 360° 胶囊追光扫边，零后台空闲开销。

### 2. 原生 Rust + Slint 剪贴板历史焕新
- 基于零 WebView2 的原生 Slint 引擎打造：默认 `400 × 600` 极简单栏，点击展开按钮即可向右侧**零闪烁**延展独立详情侧翼，原窗口位置纹丝不动。
- 卡片全面升级为高清宽幅图片缩略图（高 DPI 原图直解）、极简右上角时间标签与精准垂直光学居中的思源黑体胶囊筛选栏。

### 3. 星尘彗星鼠标手势
- Direct2D 零分配重写鼠标手势轨迹：底层柔光星云 + 中层主题色渐细彗星光带 + 高亮星核 + 闪烁四芒星芒，并彻底移除未命中手势时的暗灰降级。

### 4. 紧凑型托盘控制舱与四域侧边栏
- 设置页左侧导航按四大正交业务域（「捕获与剪贴流转」「键鼠操控与输入提效」「文件检索与系统增强」「演示教学与远程协助」）清晰分组。
- 托盘控制舱采用高对比度模块开关与紧凑型高频快捷操作区，一键直达常用工具。

### 5. 现代液态玻璃任务管理器
- 原生 C++20 遥测采集引擎 + 实时性能曲线（CPU/内存/磁盘/网络/GPU）、进程树管理、TCP/UDP 端口反查与文件占用解锁联动，按需秒开、关闭即释放内存。

### 6. 折射水晶棱镜品牌图标
- 全套 12 阶高分屏多尺寸图标（`16px ~ 256px`），同时配备深/浅 Windows 任务栏自适应单色托盘图标与矢量界面标志。

### 7. 液态玻璃软件卸载器与零驱动混合安装追踪
- **Win32 + 微软商店双源管理**：秒开列表并按需异步补全缺失图标与目录体积（含无 `InstallLocation` 的第三方桌面软件与 MSIX 包数据），支持同日安装时间精确到秒排序、强力移除、静默卸载、失效条目清理及 HTML/CSV 导出。
- **置信度分级残留清理**：自动扫描安装目录、`AppData`/`ProgramData`、快捷方式目标、注册表、`Software\Classes`、防火墙规则、Windows 服务与计划任务；默认移入回收站并在删注册表前导出 UTF-16LE `.reg` 备份，遇占用直连文件占用解锁（支持结束进程、重启资源管理器与重启后删除）。
- **零驱动混合安装追踪（Install Monitor）**：选定 `.exe` / `.msi` 后仅在安装期间按需开启 `ReadDirectoryChangesW` 并结合注册表/服务/计划任务快照 diff，自动降噪折叠并落盘追踪记录；与内置下载管理器联动，安装包下载完成后可一键「追踪并安装」并回溯下载来源域名与链接；零内核驱动、零注入、关闭窗口与追踪结束即刻回收线程，且绝不唤醒搜索服务。

---

## 核心能力一览

| 领域 | 模块 | 核心能力 |
| :--- | :--- | :--- |
| **捕获与剪贴流转** | 截图与录屏 | 区域/长截图、精准标注、120Hz 分组桌面贴图、智能跟随缩放录屏演播室（MP4 / GIF / WebP） |
| | 文本识别与翻译 | 50 语种本地离线 OCR、Live Text 自由选字、1:1 原位截图翻译（支持免配通道与 BYOK / Ollama） |
| | 剪贴板历史 | 持久化去重存储、跨重启保留、多选有序合并粘贴、原生跨应用拖拽粘贴 |
| **键鼠操控与输入提效** | 鼠标手势与触发角 | 全局星尘彗星轨迹手势、屏幕四角触发动作、支持自定义命令与脚本 |
| | 文本扩展器 | 系统级短语缩写即时展开、动态宏变量、密码管理器隐私防污染保护 |
| | 窗口管理与键位映射 | 独立 Rust 窗口管理引擎（分屏布局、工作区、Fluent Alt+Tab）与全局改键 |
| **文件检索与系统增强** | 极速文件与内容搜索 | NTFS MFT 毫秒级索引、应用/命令/浏览器书签检索、正文全文检索、CLI / MCP 接口 |
| | 文件对话框助手 | 在系统保存/打开对话框中提供 Listary 风格内联搜索与快速跳转 |
| | 文件占用解锁 | 快速扫描文件/目录句柄占用进程并支持安全解锁 |
| | QuickLook 快速预览 | 空格键秒开图片、代码、文本、压缩包、字体等常见格式 |
| | 任务管理器 | 实时性能曲线、进程分组/效率模式、网络连接与占用联动 |
| | 软件卸载器 | Win32/商店双源卸载、强制移除、分级残留扫描、回收站删除、`.reg` 备份与零驱动混合安装追踪 |

---

## 技术架构

- **原生宿主与插件内核**：C++20 / Win32 / Direct2D / WebView2，插件化按需加载，主进程常驻极低内存占用。
- **原生 Rust 独立引擎**：
  - `src/clipboard_ui`：Slint + Rust 零 WebView2 剪贴板历史界面引擎
  - `src/window_kit`：纯 Rust 独立窗口管理伴生引擎
  - `src/viewer`：Rust 原生看图器
  - `src/native_ui`：原生 Slint 轻量弹窗宿主
- **前端界面层**：React + TypeScript + Vite，内置 16 套完整同构语言包与 8 重自动化静态质量门禁（i18n、原生词典、日志国际化、CSS 变量、排版底线、内存冷路径修剪、编码规范、模块目录一致性）。

---

## 快速开始与源码构建

### 环境要求
- Windows 10 / 11（x64 或 ARM64）
- Visual Studio 2022（含 C++ 桌面开发与 CMake 组件）
- Node.js 22+
- Rust Toolchain（`stable-x86_64-pc-windows-msvc`）

### 构建步骤

```powershell
# 1. 克隆仓库
git clone https://github.com/Felixz6/FuyuKit.git
cd FuyuKit

# 2. 构建前端并校验 8 重静态门禁
npm --prefix ui ci
npm --prefix ui run lint
npm --prefix ui run vite:build

# 3. 构建原生 Rust 剪贴板界面引擎
cargo build --manifest-path src/clipboard_ui/Cargo.toml --release

# 4. 使用 CMake 编译 Release 原生主程序与插件
cmake --build build --config Release --target Tools3000 -j 8
```

> 本地部署时可将 `build\bin\Release\Tools3000.exe` 复制为 `FuyuKit.exe`（程序已在文件对话框、OCR/录屏子进程与自检白名单中原生兼容 `FuyuKit.exe` 进程名）。

---

## 上游致谢与开源协议

本项目基于 **Yy1 (`@yuan278501381`)** 创建的优秀开源项目 **[Tools3000](https://github.com/yuan278501381/Tools3000)** 进行二次开发与视觉/交互深度定制。衷心感谢原作者及所有社区贡献者的卓越工程基础。

- 开源协议：**GNU General Public License v3.0 ([LICENSE](LICENSE))**（附带 [LICENSE-EXCEPTION.md](LICENSE-EXCEPTION.md) Windows 系统库与 WebView2 链接豁免条款）
- 版权声明：`Copyright (c) 2026 Yy1 (yuan278501381) & Tools3000 contributors`
