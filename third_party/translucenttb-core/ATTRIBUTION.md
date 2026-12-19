# TranslucentTB Core (ExplorerTAP) Attribution

- **Upstream Project**: TranslucentTB (`https://github.com/TranslucentTB/TranslucentTB`)
- **Upstream Commit**: `62276f0d1b43be03ada0ae90063f2cb95a74c2f3` (2026-11-24)
- **License**: GNU General Public License v3.0 (GPL-3.0). See [LICENSE.md](LICENSE.md).
- **Retained Scope**: Only the Windows 11 `ExplorerTAP` taskbar visual-tree appearance engine (`TaskbarTap.dll`).
  All WinUI 2 / `Microsoft.UI.Xaml` UI, tray icon, MSIX packaging, updater, auto-start, `ExplorerHooks` / Detours API hooking, and `rapidjson` / `ProgramLog` modules are omitted.
- **Minimal Adaptations for FuyuKit**:
  1. Replaced `detours` remote payload marker with per-PID named events (`Local\FuyuKit.TaskbarTap.*`) carrying a Medium-IL-accessible security descriptor so elevated hosts can attach cleanly to Medium-IL `explorer.exe`.
  2. Replaced the small subset of `wil` helpers used by `ExplorerTAP` with self-contained standard Win32/C++/WinRT RAII wrappers (`tap_compat.hpp`), removing external `wil` and `detours` build dependencies.
  3. Removed MSIX-only `KillExplorerWhenPackageUninstalls` / `Windows.Management.Deployment` dependency.
  4. Replaced cross-process COM ROT (`RegisterActiveObject` / `GetActiveObject`) and MIDL proxy/stub marshaling with a per-PID Named Pipe (`\\.\pipe\FuyuKit.TaskbarTap.<pid>`) restricted to `SYSTEM`, `Administrators`, and the current user SID with Medium mandatory label, so elevated (High-IL) FuyuKit hosts communicate reliably with Medium-IL `explorer.exe`. Assigned a dedicated `CLSID_TAPSite` for in-process `InitializeXamlDiagnosticsEx` activation.
  5. Integrated into FuyuKit CMake build using Windows SDK C++/WinRT headers (no `midl.exe` proxy/stub generation required).
  6. Note on licensing: This component remains solely under GPL-3.0 as published by TranslucentTB contributors; FuyuKit's `LICENSE-EXCEPTION.md` Section 7 WebView2 linking exception applies only to FuyuKit-copyrighted code, and `TaskbarTap.dll` is built and shipped as a separate binary.
