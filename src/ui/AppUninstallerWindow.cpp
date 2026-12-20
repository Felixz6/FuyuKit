// ─────────────────────────────────────────────────────────────────────────────
// AppUninstallerWindow.cpp — 独立 Apple 液态玻璃软件卸载器 WebView2 窗口实现
// ─────────────────────────────────────────────────────────────────────────────

#include "ui/AppUninstallerWindow.h"

#include "../resource.h"
#include "core/config/ConfigManager.h"
#include "core/events/MainThreadDispatcher.h"
#include "core/ipc/MessageBridge.h"
#include "core/logger/Logger.h"
#include "core/uninstaller/AppUninstallerEngine.h"
#include "core/utils/DpiUtils.h"
#include "core/utils/DragCursorUtils.h"
#include "core/utils/ThemeUtils.h"
#include "core/utils/TraceId.h"
#include "core/utils/WinUtils.h"
#include "ui/KeyboardPipeline.h"
#include "ui/WebViewDpi.h"
#include "ui/WebViewSecurity.h"

#include <WebView2.h>
#include <commctrl.h>
#include <dwmapi.h>
#include <windowsx.h>
#include <wrl/event.h>

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <nlohmann/json.hpp>
#include <utility>

#pragma comment(lib, "dwmapi.lib")
#pragma comment(lib, "comctl32.lib")

using namespace Microsoft::WRL;

namespace tools3000::ui {

namespace {

constexpr const wchar_t* kAppUninstallerWindowClass = L"FuyuKit_AppUninstallerWindow";

bool isUninstallerDarkTheme() {
    const std::string theme = tools3000::core::ConfigManager::instance().get<std::string>("/general/theme", "dark");
    if (theme == "light") return false;
    if (theme == "dark") return true;
    return tools3000::core::WinUtils::isSystemDarkMode();
}

LRESULT CALLBACK AppUninstallerWebViewResizeSubclassProc(
    HWND hwnd, UINT uMsg, WPARAM wParam, LPARAM lParam,
    UINT_PTR /*uIdSubclass*/, DWORD_PTR dwRefData) {
    if (uMsg == WM_NCHITTEST) {
        HWND parentHwnd = reinterpret_cast<HWND>(dwRefData);
        if (parentHwnd && IsWindow(parentHwnd) && !IsZoomed(parentHwnd)) {
            POINT pt = {GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)};
            RECT rc{};
            GetWindowRect(parentHwnd, &rc);
            const float scale = tools3000::core::dpi::scaleForWindow(parentHwnd);
            const int border = tools3000::core::dpi::scaleMetric(8, scale);
            if (pt.x < rc.left + border || pt.x >= rc.right - border ||
                pt.y < rc.top + border || pt.y >= rc.bottom - border) {
                return HTTRANSPARENT;
            }
        }
    }
    return DefSubclassProc(hwnd, uMsg, wParam, lParam);
}

void hookAppUninstallerChildWindows(HWND parentHwnd) {
    if (!parentHwnd || !IsWindow(parentHwnd)) return;
    EnumChildWindows(parentHwnd, [](HWND child, LPARAM lParam) -> BOOL {
        SetWindowSubclass(child, AppUninstallerWebViewResizeSubclassProc, 1003, static_cast<DWORD_PTR>(lParam));
        return TRUE;
    }, reinterpret_cast<LPARAM>(parentHwnd));
}

std::wstring resolveAppUninstallerWindowTitle() {
    const bool zh = tools3000::core::isUiLanguageChinese();
    const bool elevated = tools3000::core::WinUtils::isCurrentProcessElevated();
    if (zh) {
        return elevated ? L"FuyuKit 软件卸载器 (管理员)" : L"FuyuKit 软件卸载器";
    }
    return elevated ? L"FuyuKit App Uninstaller (Administrator)" : L"FuyuKit App Uninstaller";
}

}  // namespace

AppUninstallerWindow& AppUninstallerWindow::instance() {
    static AppUninstallerWindow inst;
    return inst;
}

void AppUninstallerWindow::show(HINSTANCE hInstance) {
    tools3000::core::TraceId::Scope scope;
    if (hInstance) m_hInstance = hInstance;
    else if (!m_hInstance) m_hInstance = GetModuleHandleW(nullptr);

    if (m_hwnd && IsWindow(m_hwnd)) {
        KillTimer(m_hwnd, IDT_IDLE_DESTROY);
        const std::wstring title = resolveAppUninstallerWindowTitle();
        SetWindowTextW(m_hwnd, title.c_str());

        if (m_webViewReady && m_webView && m_controller) {
            smoothPresent();
        } else {
            m_showWhenReady = true;
            SetTimer(m_hwnd, IDT_COLD_SHOW_FALLBACK, COLD_SHOW_FALLBACK_MS, nullptr);
            if (m_webView) {
                (void)tryResumeWebViewOrRecover("uninstaller_show_resume");
            } else if (!m_webViewInitializing) {
                initializeWebView2();
            }
        }
        return;
    }

    m_showWhenReady = true;
    if (!createWindow(m_hInstance)) {
        LOG_ERROR("AppUninstallerWindow: CreateWindowExW failed");
        return;
    }

    SetTimer(m_hwnd, IDT_COLD_SHOW_FALLBACK, COLD_SHOW_FALLBACK_MS, nullptr);
    initializeWebView2();
}

void AppUninstallerWindow::toggle(HINSTANCE hInstance) {
    if (isVisible() && !m_minimized.load() && isForegroundActive()) {
        hide();
    } else {
        show(hInstance);
    }
}

void AppUninstallerWindow::hide() {
    if (!m_hwnd || !IsWindow(m_hwnd)) return;
    persistGeometry();
    KillTimer(m_hwnd, IDT_COLD_SHOW_FALLBACK);
    m_showWhenReady = false;
    m_visible = false;

    if (m_controller) {
        m_controller->put_IsVisible(FALSE);
    }
    ShowWindow(m_hwnd, SW_HIDE);

    if (m_webView) {
        requestSuspendWebViewOrRecover("uninstaller_hide_suspend");
    }
    tools3000::core::AppUninstallerEngine::instance().invalidateCache();
    tools3000::core::WinUtils::scheduleQuietIdleTrim(3000);
    SetTimer(m_hwnd, IDT_IDLE_DESTROY, IDLE_DESTROY_MS, nullptr);
}

void AppUninstallerWindow::destroy() {
    unregisterEnvironmentLostListener();
    m_suspendController.abandon();
    ++m_generation;
    m_resettingWebView = false;

    tools3000::core::MessageBridge::instance().unregisterEventPusher("appuninstaller");
    if (m_hwnd && IsWindow(m_hwnd)) {
        KillTimer(m_hwnd, IDT_IDLE_DESTROY);
        KillTimer(m_hwnd, IDT_COLD_SHOW_FALLBACK);
    }
    if (m_controller) {
        m_controller->Close();
        m_controller = nullptr;
    }
    m_webView = nullptr;
    m_environment = nullptr;
    m_envLease.reset();

    const HWND hwnd = std::exchange(m_hwnd, nullptr);
    if (hwnd && IsWindow(hwnd)) {
        DestroyWindow(hwnd);
    }
    m_visible = false;
    m_minimized = false;
    m_webViewReady = false;
    m_webViewInitializing = false;
    m_pendingEvents.clear();
    tools3000::core::AppUninstallerEngine::instance().invalidateCache();
    tools3000::core::WinUtils::trimWorkingSet();
}

bool AppUninstallerWindow::isVisible() const {
    return m_visible.load() && m_hwnd && IsWindowVisible(m_hwnd);
}

bool AppUninstallerWindow::isForegroundActive() const {
    if (!m_hwnd || !IsWindow(m_hwnd)) return false;
    HWND fg = GetForegroundWindow();
    if (!fg) return false;
    return fg == m_hwnd || IsChild(m_hwnd, fg) != FALSE;
}

bool AppUninstallerWindow::isMaximized() const {
    return m_hwnd && IsWindow(m_hwnd) && IsZoomed(m_hwnd) != FALSE;
}

void AppUninstallerWindow::minimize() {
    if (m_hwnd && IsWindow(m_hwnd)) {
        ShowWindow(m_hwnd, SW_MINIMIZE);
    }
}

void AppUninstallerWindow::toggleMaximize() {
    if (!m_hwnd || !IsWindow(m_hwnd)) return;
    ShowWindow(m_hwnd, IsZoomed(m_hwnd) ? SW_RESTORE : SW_MAXIMIZE);
}

void AppUninstallerWindow::close() {
    hide();
}

void AppUninstallerWindow::dragMove() {
    if (!m_hwnd || !IsWindow(m_hwnd)) return;
    ReleaseCapture();
    m_draggingWindowMove = true;
    SetCursor(tools3000::core::DragCursorUtils::getGrabCursorForWindow(m_hwnd, true));
    SendMessageW(m_hwnd, WM_NCLBUTTONDOWN, HTCAPTION, 0);
    m_draggingWindowMove = false;
}

void AppUninstallerWindow::startResize(const std::string& edge) {
    if (!m_hwnd || !IsWindow(m_hwnd) || IsZoomed(m_hwnd)) return;
    WPARAM hit = 0;
    if (edge == "n" || edge == "top") hit = HTTOP;
    else if (edge == "s" || edge == "bottom") hit = HTBOTTOM;
    else if (edge == "w" || edge == "left") hit = HTLEFT;
    else if (edge == "e" || edge == "right") hit = HTRIGHT;
    else if (edge == "nw" || edge == "top_left") hit = HTTOPLEFT;
    else if (edge == "ne" || edge == "top_right") hit = HTTOPRIGHT;
    else if (edge == "sw" || edge == "bottom_left") hit = HTBOTTOMLEFT;
    else if (edge == "se" || edge == "bottom_right") hit = HTBOTTOMRIGHT;
    if (hit == 0) return;

    ReleaseCapture();
    SendMessageW(m_hwnd, WM_NCLBUTTONDOWN, hit, 0);
}

void AppUninstallerWindow::showSystemMenu(int screenX, int screenY) {
    if (!m_hwnd || !IsWindow(m_hwnd)) return;
    HMENU hMenu = GetSystemMenu(m_hwnd, FALSE);
    if (!hMenu) return;

    const bool zoomed = IsZoomed(m_hwnd) != FALSE;
    EnableMenuItem(hMenu, SC_RESTORE, zoomed ? MF_ENABLED : MF_GRAYED);
    EnableMenuItem(hMenu, SC_MAXIMIZE, zoomed ? MF_GRAYED : MF_ENABLED);
    EnableMenuItem(hMenu, SC_SIZE, zoomed ? MF_GRAYED : MF_ENABLED);
    EnableMenuItem(hMenu, SC_MOVE, zoomed ? MF_GRAYED : MF_ENABLED);

    POINT pt{};
    if (screenX >= 0 && screenY >= 0) {
        pt.x = screenX;
        pt.y = screenY;
    } else {
        GetCursorPos(&pt);
    }

    const UINT cmd = TrackPopupMenu(
        hMenu, TPM_RETURNCMD | TPM_RIGHTBUTTON,
        pt.x, pt.y, 0, m_hwnd, nullptr);
    if (cmd != 0) {
        PostMessageW(m_hwnd, WM_SYSCOMMAND, cmd, 0);
    }
}

void AppUninstallerWindow::pushEventToFrontend(const std::string& eventName, const std::string& dataJson) {
    tools3000::core::MainThreadDispatcher::instance().post([this, eventName, dataJson]() {
        if (!m_webView || !m_webViewReady) return;
        const std::string payload = "{\"type\":\"event\",\"event\":\"" + eventName + "\",\"data\":" + dataJson + "}";
        if (!isVisible() || m_minimized.load()) {
            m_pendingEvents[eventName] = payload;
            return;
        }
        const std::wstring wMsg = tools3000::core::WinUtils::utf8ToWstring(payload);
        m_webView->PostWebMessageAsString(wMsg.c_str());
    });
}

void AppUninstallerWindow::flushPendingEvents() {
    if (!m_webView || !m_webViewReady || m_pendingEvents.empty()) return;
    auto queued = std::move(m_pendingEvents);
    m_pendingEvents.clear();
    for (const auto& [_, payload] : queued) {
        const std::wstring wMsg = tools3000::core::WinUtils::utf8ToWstring(payload);
        m_webView->PostWebMessageAsString(wMsg.c_str());
    }
}

void AppUninstallerWindow::smoothPresent() {
    if (!m_hwnd || !IsWindow(m_hwnd)) return;
    KillTimer(m_hwnd, IDT_COLD_SHOW_FALLBACK);

    if (IsIconic(m_hwnd)) {
        ShowWindow(m_hwnd, SW_RESTORE);
    } else {
        ShowWindow(m_hwnd, SW_SHOW);
    }
    (void)tools3000::core::WinUtils::activateWindowForeground(m_hwnd);
    SetActiveWindow(m_hwnd);
    SetFocus(m_hwnd);
    m_visible = true;
    m_minimized = false;

    if (m_webView && !tryResumeWebViewOrRecover("uninstaller_present_resume")) {
        return;
    }
    if (m_controller) {
        const HRESULT visHr = m_controller->put_IsVisible(TRUE);
        if (WebViewEnvironmentManager::isInvalidStateHresult(visHr)) {
            m_showWhenReady = true;
            resetZombieWebView(true, true, "uninstaller_present_invalid_state");
            return;
        }
        syncWebViewDpi(m_controller.Get(), m_hwnd);
        m_controller->MoveFocus(COREWEBVIEW2_MOVE_FOCUS_REASON_PROGRAMMATIC);
    }
    flushPendingEvents();
}

void AppUninstallerWindow::applyPersistedPlacementIfAny(
    int& outX, int& outY, int& outW, int& outH, bool& outHasPlacement) const {
    auto& cfg = tools3000::core::ConfigManager::instance();
    const int x = cfg.get<int>("/appUninstaller/windowX", -999999);
    const int y = cfg.get<int>("/appUninstaller/windowY", -999999);
    const int w = cfg.get<int>("/appUninstaller/windowWidth", 0);
    const int h = cfg.get<int>("/appUninstaller/windowHeight", 0);
    if (x != -999999 && y != -999999 && w >= MinWidth && h >= MinHeight) {
        outX = x;
        outY = y;
        outW = w;
        outH = h;
        outHasPlacement = true;
    } else {
        outHasPlacement = false;
    }
}

void AppUninstallerWindow::persistGeometry() {
    if (!m_hwnd || !IsWindow(m_hwnd) || IsIconic(m_hwnd) || IsZoomed(m_hwnd)) return;
    RECT rc{};
    if (!GetWindowRect(m_hwnd, &rc)) return;
    const int w = rc.right - rc.left;
    const int h = rc.bottom - rc.top;
    if (w < MinWidth || h < MinHeight) return;

    nlohmann::json patch = {
        {"appUninstaller", {
            {"windowX", rc.left},
            {"windowY", rc.top},
            {"windowWidth", w},
            {"windowHeight", h},
        }}
    };
    tools3000::core::ConfigManager::instance().mergePatch(patch, "/appUninstaller");
}

bool AppUninstallerWindow::createWindow(HINSTANCE hInstance) {
    m_suspendController.reset();

    int px = 0, py = 0, pw = BaseWidth, ph = BaseHeight;
    bool hasPlacement = false;
    applyPersistedPlacementIfAny(px, py, pw, ph, hasPlacement);

    const POINT origin{hasPlacement ? px : 0, hasPlacement ? py : 0};
    const HMONITOR monitor = hasPlacement
        ? MonitorFromPoint(origin, MONITOR_DEFAULTTONEAREST)
        : tools3000::core::dpi::activeMonitor();
    const RECT work = tools3000::core::dpi::workArea(monitor);
    const unsigned dpi = tools3000::core::dpi::effectiveDpiForMonitor(monitor);
    const float scale = tools3000::core::dpi::scaleForDpi(dpi);

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.style = CS_HREDRAW | CS_VREDRAW;
    wc.lpfnWndProc = windowProc;
    wc.hInstance = hInstance;
    wc.hCursor = LoadCursor(nullptr, IDC_ARROW);
    wc.hbrBackground = nullptr;
    wc.lpszClassName = kAppUninstallerWindowClass;
    wc.hIcon = static_cast<HICON>(LoadImageW(
        hInstance, MAKEINTRESOURCEW(IDI_APP_ICON), IMAGE_ICON,
        GetSystemMetricsForDpi(SM_CXICON, dpi), GetSystemMetricsForDpi(SM_CYICON, dpi),
        LR_DEFAULTCOLOR | LR_SHARED));
    if (!wc.hIcon) wc.hIcon = LoadIconW(hInstance, MAKEINTRESOURCEW(IDI_APP_ICON));
    wc.hIconSm = static_cast<HICON>(LoadImageW(
        hInstance, MAKEINTRESOURCEW(IDI_APP_ICON), IMAGE_ICON,
        GetSystemMetricsForDpi(SM_CXSMICON, dpi), GetSystemMetricsForDpi(SM_CYSMICON, dpi),
        LR_DEFAULTCOLOR | LR_SHARED));
    RegisterClassExW(&wc);

    SIZE targetSize{
        tools3000::core::dpi::scaleMetric(BaseWidth, scale),
        tools3000::core::dpi::scaleMetric(BaseHeight, scale)
    };
    int x = CW_USEDEFAULT;
    int y = CW_USEDEFAULT;
    const int margin = tools3000::core::dpi::scaleMetric(24, scale);

    if (hasPlacement) {
        const RECT proposed{px, py, px + pw, py + ph};
        const RECT clamped = tools3000::core::dpi::clampWindowToWorkArea(proposed, work);
        x = clamped.left;
        y = clamped.top;
        targetSize.cx = clamped.right - clamped.left;
        targetSize.cy = clamped.bottom - clamped.top;
    } else {
        targetSize = tools3000::core::dpi::fitSizeToWorkArea(targetSize, work, margin);
        x = work.left + (work.right - work.left - targetSize.cx) / 2;
        y = work.top + (work.bottom - work.top - targetSize.cy) / 2;
    }

    const std::wstring title = resolveAppUninstallerWindowTitle();
    m_hwnd = CreateWindowExW(
        WS_EX_APPWINDOW,
        kAppUninstallerWindowClass,
        title.c_str(),
        WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN,
        x, y, targetSize.cx, targetSize.cy,
        nullptr, nullptr, hInstance, this);

    if (!m_hwnd) {
        LOG_ERROR("AppUninstallerWindow: CreateWindowExW failed, error={}", GetLastError());
        return false;
    }

    MARGINS margins = {1, 1, 1, 1};
    DwmExtendFrameIntoClientArea(m_hwnd, &margins);
    SetWindowPos(m_hwnd, nullptr, 0, 0, 0, 0,
                 SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_FRAMECHANGED);

    const int radius = static_cast<int>(12 * scale);
    tools3000::core::WinUtils::applyUniversalRoundedCorners(m_hwnd, targetSize.cx, targetSize.cy, radius);
    tools3000::core::WinUtils::setWindowAppUserModelId(m_hwnd, L"Felixz6.FuyuKit");

    SetWindowLongPtrW(m_hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(this));
    if (wc.hIcon) SendMessageW(m_hwnd, WM_SETICON, ICON_BIG, reinterpret_cast<LPARAM>(wc.hIcon));
    if (wc.hIconSm) SendMessageW(m_hwnd, WM_SETICON, ICON_SMALL, reinterpret_cast<LPARAM>(wc.hIconSm));

    return true;
}

void AppUninstallerWindow::ensureEnvironmentLostListener() {
    if (m_envLostListenerId != 0) return;
    m_envLostListenerId = WebViewEnvironmentManager::instance().registerEnvironmentLostListener(
        [this](uint64_t /*lostGen*/) {
            if (!m_hwnd || !IsWindow(m_hwnd)) return;
            if (!m_controller && !m_webView && !m_webViewInitializing) return;
            const bool wantVisible = isVisible() || m_showWhenReady;
            resetZombieWebView(false, wantVisible, "uninstaller_environment_lost");
        });
}

void AppUninstallerWindow::unregisterEnvironmentLostListener() {
    if (m_envLostListenerId != 0) {
        WebViewEnvironmentManager::instance().unregisterEnvironmentLostListener(m_envLostListenerId);
        m_envLostListenerId = 0;
    }
}

void AppUninstallerWindow::resetZombieWebView(bool rebuildEnvironment, bool showAfterRebuild, const char* reason) {
    if (m_resettingWebView) return;
    m_resettingWebView = true;
    LOG_WARN("AppUninstallerWindow: resetting WebView2 (reason={})", reason ? reason : "unknown");

    m_suspendController.abandon();
    ++m_generation;
    tools3000::core::MessageBridge::instance().unregisterEventPusher("appuninstaller");

    if (m_controller) {
        m_controller->Close();
        m_controller = nullptr;
    }
    m_webView = nullptr;
    m_environment = nullptr;
    m_envLease.reset();
    m_webViewReady = false;
    m_webViewInitializing = false;

    if (rebuildEnvironment) {
        WebViewEnvironmentManager::instance().invalidateEnvironment(0, reason ? reason : "uninstaller_reset");
    }

    m_resettingWebView = false;
    if (showAfterRebuild && m_hwnd && IsWindow(m_hwnd)) {
        m_showWhenReady = true;
        initializeWebView2();
    }
}

bool AppUninstallerWindow::tryResumeWebViewOrRecover(const char* trigger) {
    if (!m_webView) return false;
    const HRESULT hr = m_suspendController.resume(m_webView.Get(), "appuninstaller");
    if (WebViewEnvironmentManager::isInvalidStateHresult(hr)) {
        const bool wantVisible = isVisible() || m_showWhenReady;
        if (wantVisible) m_showWhenReady = true;
        resetZombieWebView(true, wantVisible, trigger ? trigger : "uninstaller_resume_invalid_state");
        return false;
    }
    return true;
}

void AppUninstallerWindow::requestSuspendWebViewOrRecover(const char* trigger) {
    if (!m_webView) return;
    const HRESULT hr = m_suspendController.requestSuspend(m_webView.Get(), "appuninstaller");
    if (WebViewEnvironmentManager::isInvalidStateHresult(hr)) {
        resetZombieWebView(true, false, trigger ? trigger : "uninstaller_suspend_invalid_state");
    }
}

std::string AppUninstallerWindow::getUIEntryUrl() const {
    const auto exeDir = tools3000::core::WinUtils::getExeDirectory();
    const auto devFile = exeDir / L".." / L".." / L"ui" / L".dev-server-url";
    std::error_code ec;
    if (std::filesystem::exists(devFile, ec)) {
        std::ifstream ifs(devFile);
        std::string url;
        if (std::getline(ifs, url) && !url.empty()) {
            while (!url.empty() && (url.back() == '\r' || url.back() == '\n' || url.back() == '/')) {
                url.pop_back();
            }
            if (!url.empty()) {
                return url + "/?uninstaller=1";
            }
        }
    }
    return "https://tools3000.local/index.html?uninstaller=1";
}

void AppUninstallerWindow::initializeWebView2() {
    ensureEnvironmentLostListener();
    const uint64_t generation = ++m_generation;
    m_webViewInitializing = true;
    m_envLease = WebViewEnvironmentManager::instance().acquireSurfaceLease();

    WebViewEnvironmentManager::instance().acquire(
        [this, generation](HRESULT result, ICoreWebView2Environment* environment) {
            if (generation != m_generation.load() || !m_hwnd || !IsWindow(m_hwnd)) {
                return;
            }
            if (FAILED(result) || !environment) {
                m_webViewInitializing = false;
                m_envLease.reset();
                LOG_ERROR("AppUninstallerWindow: acquire WebView2 environment failed, hr=0x{:08X}",
                          static_cast<unsigned>(result));
                return;
            }

            m_environment = environment;
            const HRESULT ctrlHr = environment->CreateCoreWebView2Controller(
                m_hwnd,
                Callback<ICoreWebView2CreateCoreWebView2ControllerCompletedHandler>(
                    [this, generation](HRESULT readyResult, ICoreWebView2Controller* controller) -> HRESULT {
                        if (generation != m_generation.load() || !m_hwnd || !IsWindow(m_hwnd)) {
                            if (controller) controller->Close();
                            return S_OK;
                        }
                        if (FAILED(readyResult) || !controller) {
                            m_webViewInitializing = false;
                            m_envLease.reset();
                            LOG_ERROR("AppUninstallerWindow: CreateCoreWebView2Controller failed, hr=0x{:08X}",
                                      static_cast<unsigned>(readyResult));
                            return readyResult;
                        }
                        m_controller = controller;
                        const HRESULT hrWeb = controller->get_CoreWebView2(&m_webView);
                        if (FAILED(hrWeb) || !m_webView) {
                            m_webViewInitializing = false;
                            return hrWeb;
                        }
                        onWebView2Ready();
                        return S_OK;
                    }).Get());
            if (FAILED(ctrlHr) && generation == m_generation.load()) {
                m_webViewInitializing = false;
                m_envLease.reset();
            }
        });
}

void AppUninstallerWindow::onWebView2Ready() {
    if (!m_webView || !m_controller) return;
    const uint64_t generation = m_generation.load();
    WebViewEnvironmentManager::applyReducedGpuFlagIfNeeded(m_webView.Get());

    ComPtr<ICoreWebView2Controller2> controller2;
    if (SUCCEEDED(m_controller.As(&controller2)) && controller2) {
        const COLORREF bg = isUninstallerDarkTheme() ? RGB(15, 23, 42) : RGB(248, 250, 252);
        COREWEBVIEW2_COLOR solidBg = {255, GetRValue(bg), GetGValue(bg), GetBValue(bg)};
        controller2->put_DefaultBackgroundColor(solidBg);
    }

    m_controller->put_IsVisible(FALSE);
    RECT bounds{};
    GetClientRect(m_hwnd, &bounds);
    m_controller->put_Bounds(bounds);
    syncWebViewDpi(m_controller.Get(), m_hwnd);

    ComPtr<ICoreWebView2Settings> settings;
    if (SUCCEEDED(m_webView->get_Settings(&settings)) && settings) {
        settings->put_IsScriptEnabled(TRUE);
        settings->put_AreDefaultScriptDialogsEnabled(TRUE);
        settings->put_IsWebMessageEnabled(TRUE);
        settings->put_IsStatusBarEnabled(FALSE);
        settings->put_AreDefaultContextMenusEnabled(FALSE);
        ComPtr<ICoreWebView2Settings3> settings3;
        if (SUCCEEDED(settings.As(&settings3)) && settings3) {
            settings3->put_AreBrowserAcceleratorKeysEnabled(FALSE);
        }
#ifdef _DEBUG
        settings->put_AreDevToolsEnabled(TRUE);
#else
        settings->put_AreDevToolsEnabled(FALSE);
#endif
    }

    const auto uiFolder = (tools3000::core::WinUtils::getExeDirectory() / L"ui").wstring();
    std::error_code ec;
    if (std::filesystem::exists(uiFolder, ec)) {
        ComPtr<ICoreWebView2_3> webView3;
        if (SUCCEEDED(m_webView.As(&webView3)) && webView3) {
            webView3->SetVirtualHostNameToFolderMapping(
                L"tools3000.local", uiFolder.c_str(),
                COREWEBVIEW2_HOST_RESOURCE_ACCESS_KIND_DENY_CORS);
        }
    }

    web_security::applyNavigationPolicy(m_webView.Get());
    KeyboardPipeline::applyWebKeyboardPolicy(m_controller.Get(), false);

    m_webView->add_WebMessageReceived(
        Callback<ICoreWebView2WebMessageReceivedEventHandler>(
            [this, generation](ICoreWebView2*, ICoreWebView2WebMessageReceivedEventArgs* args) -> HRESULT {
                if (generation != m_generation.load()) return S_OK;
                LPWSTR rawMsg = nullptr;
                if (SUCCEEDED(args->TryGetWebMessageAsString(&rawMsg)) && rawMsg) {
                    const std::string message = tools3000::core::WinUtils::wstringToUtf8(rawMsg);
                    CoTaskMemFree(rawMsg);
                    tools3000::core::MessageBridge::instance().handleMessageAsync(
                        message,
                        [this, generation](std::string response) {
                            tools3000::core::MainThreadDispatcher::instance().post(
                                [this, generation, response = std::move(response)]() {
                                    if (generation != m_generation.load() || !m_webView) return;
                                    const std::wstring wResp = tools3000::core::WinUtils::utf8ToWstring(response);
                                    m_webView->PostWebMessageAsString(wResp.c_str());
                                });
                        });
                }
                return S_OK;
            }).Get(),
        nullptr);

    tools3000::core::MessageBridge::instance().registerEventPusher(
        "appuninstaller",
        [this](const std::string& eventName, const nlohmann::json& data) {
            tools3000::core::MainThreadDispatcher::instance().post([this, eventName, data]() {
                if (!m_webView || !m_webViewReady) return;
                const nlohmann::json envelope = {
                    {"type", "event"}, {"event", eventName}, {"data", data}
                };
                const std::string payload = envelope.dump(-1, ' ', false, nlohmann::json::error_handler_t::replace);
                if (!isVisible() || m_minimized.load()) {
                    m_pendingEvents[eventName] = payload;
                    return;
                }
                const std::wstring msg = tools3000::core::WinUtils::utf8ToWstring(payload);
                m_webView->PostWebMessageAsString(msg.c_str());
            });
        });

    const std::string entryUrl = getUIEntryUrl();
    const std::wstring wUrl = tools3000::core::WinUtils::utf8ToWstring(entryUrl);

    m_webView->add_NavigationCompleted(
        Callback<ICoreWebView2NavigationCompletedEventHandler>(
            [this, generation](ICoreWebView2*, ICoreWebView2NavigationCompletedEventArgs*) -> HRESULT {
                if (generation != m_generation.load()) return S_OK;
                m_webViewInitializing = false;
                m_webViewReady = true;
                if (m_showWhenReady) {
                    m_showWhenReady = false;
                    smoothPresent();
                } else if (!isVisible() || m_minimized.load()) {
                    if (m_controller) m_controller->put_IsVisible(FALSE);
                    if (m_webView) requestSuspendWebViewOrRecover("uninstaller_nav_hidden_suspend");
                } else {
                    flushPendingEvents();
                }
                return S_OK;
            }).Get(),
        nullptr);

    m_webView->Navigate(wUrl.c_str());
    hookAppUninstallerChildWindows(m_hwnd);
}

LRESULT CALLBACK AppUninstallerWindow::windowProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    auto* self = reinterpret_cast<AppUninstallerWindow*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    LRESULT ncResult = 0;
    if (tools3000::core::WinUtils::handleFramelessNonClientMessage(hwnd, msg, wParam, lParam, ncResult)) {
        return ncResult;
    }
    if (KeyboardPipeline::filterWindowMessage(hwnd, msg, wParam, lParam)) {
        return 0;
    }

    switch (msg) {
        case WM_TIMER: {
            if (wParam == IDT_IDLE_DESTROY) {
                KillTimer(hwnd, IDT_IDLE_DESTROY);
                if (self && !self->isVisible()) {
                    self->destroy();
                }
                return 0;
            }
            if (wParam == IDT_COLD_SHOW_FALLBACK) {
                KillTimer(hwnd, IDT_COLD_SHOW_FALLBACK);
                if (self && self->m_showWhenReady && !self->m_webViewReady && !IsWindowVisible(hwnd)) {
                    ShowWindow(hwnd, SW_SHOW);
                    (void)tools3000::core::WinUtils::activateWindowForeground(hwnd);
                    self->m_visible = true;
                    InvalidateRect(hwnd, nullptr, FALSE);
                }
                return 0;
            }
            return DefWindowProcW(hwnd, msg, wParam, lParam);
        }

        case WM_NCCALCSIZE: {
            if (wParam && IsZoomed(hwnd)) {
                auto* params = reinterpret_cast<NCCALCSIZE_PARAMS*>(lParam);
                HMONITOR hMon = MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST);
                MONITORINFO mi = {sizeof(mi)};
                if (GetMonitorInfoW(hMon, &mi)) {
                    params->rgrc[0] = mi.rcWork;
                }
            }
            return 0;
        }

        case WM_NCHITTEST: {
            if (!IsZoomed(hwnd)) {
                POINT pt = {GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)};
                RECT rc{};
                GetWindowRect(hwnd, &rc);
                const float scale = tools3000::core::dpi::scaleForWindow(hwnd);
                const int border = tools3000::core::dpi::scaleMetric(8, scale);
                if (pt.y < rc.top + border && pt.x < rc.left + border) return HTTOPLEFT;
                if (pt.y < rc.top + border && pt.x >= rc.right - border) return HTTOPRIGHT;
                if (pt.y >= rc.bottom - border && pt.x < rc.left + border) return HTBOTTOMLEFT;
                if (pt.y >= rc.bottom - border && pt.x >= rc.right - border) return HTBOTTOMRIGHT;
                if (pt.y < rc.top + border) return HTTOP;
                if (pt.y >= rc.bottom - border) return HTBOTTOM;
                if (pt.x < rc.left + border) return HTLEFT;
                if (pt.x >= rc.right - border) return HTRIGHT;
            }
            return DefWindowProcW(hwnd, msg, wParam, lParam);
        }

        case WM_SIZE: {
            if (self) {
                if (wParam == SIZE_MINIMIZED) {
                    self->m_minimized = true;
                    if (self->m_controller) self->m_controller->put_IsVisible(FALSE);
                    if (self->m_webView) self->requestSuspendWebViewOrRecover("uninstaller_minimize_suspend");
                    return 0;
                }

                const bool restored = self->m_minimized.exchange(false);
                if (restored && self->m_webView) {
                    if (!self->tryResumeWebViewOrRecover("uninstaller_restore_resume")) {
                        return 0;
                    }
                }

                const bool maxState = (wParam == SIZE_MAXIMIZED || IsZoomed(hwnd));
                nlohmann::json data = {{"isMaximized", maxState}};
                self->pushEventToFrontend("appUninstaller:maximizedChanged", data.dump());

                const int newW = LOWORD(lParam);
                const int newH = HIWORD(lParam);
                if (newW > 0 && newH > 0) {
                    if (maxState) {
                        const DWM_WINDOW_CORNER_PREFERENCE noCorners = DWMWCP_DONOTROUND;
                        DwmSetWindowAttribute(hwnd, DWMWA_WINDOW_CORNER_PREFERENCE, &noCorners, sizeof(noCorners));
                        tools3000::core::WinUtils::clearWindowRegionIfSet(hwnd, false);
                    } else {
                        const HMONITOR monitor = MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST);
                        const float scale = tools3000::core::dpi::scaleForMonitor(monitor);
                        const int radius = static_cast<int>(12 * scale);
                        tools3000::core::WinUtils::applyUniversalRoundedCorners(hwnd, newW, newH, radius);
                    }
                }

                if (self->m_controller) {
                    syncWebViewDpi(self->m_controller.Get(), hwnd);
                    hookAppUninstallerChildWindows(hwnd);
                    if (IsWindowVisible(hwnd) && self->m_webViewReady) {
                        self->m_controller->put_IsVisible(TRUE);
                    }
                }
                if (restored) {
                    self->flushPendingEvents();
                }
            }
            return 0;
        }

        case WM_ERASEBKGND:
            return 1;

        case WM_PAINT: {
            PAINTSTRUCT ps{};
            HDC hdc = BeginPaint(hwnd, &ps);
            const COLORREF bgColor = isUninstallerDarkTheme() ? RGB(15, 23, 42) : RGB(248, 250, 252);
            HBRUSH hBrush = CreateSolidBrush(bgColor);
            if (hBrush) {
                FillRect(hdc, &ps.rcPaint, hBrush);
                DeleteObject(hBrush);
            }
            EndPaint(hwnd, &ps);
            return 0;
        }

        case WM_CLOSE: {
            if (self) self->hide();
            return 0;
        }

        case WM_EXITSIZEMOVE: {
            if (self) {
                self->m_draggingWindowMove = false;
                self->persistGeometry();
                if (!IsZoomed(hwnd)) {
                    RECT rc{};
                    if (GetWindowRect(hwnd, &rc)) {
                        const HMONITOR monitor = MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST);
                        const float scale = tools3000::core::dpi::scaleForMonitor(monitor);
                        const int radius = static_cast<int>(12 * scale);
                        tools3000::core::WinUtils::applyUniversalRoundedCorners(
                            hwnd, rc.right - rc.left, rc.bottom - rc.top, radius);
                    }
                }
            }
            return 0;
        }

        case WM_DPICHANGED: {
            const RECT* suggested = reinterpret_cast<const RECT*>(lParam);
            if (suggested) {
                SetWindowPos(hwnd, nullptr,
                             suggested->left, suggested->top,
                             suggested->right - suggested->left,
                             suggested->bottom - suggested->top,
                             SWP_NOZORDER | SWP_NOACTIVATE);
            }
            if (self && self->m_controller) {
                syncWebViewDpi(self->m_controller.Get(), hwnd);
            }
            if (self) self->persistGeometry();
            return 0;
        }

        case WM_GETMINMAXINFO: {
            auto* mmi = reinterpret_cast<MINMAXINFO*>(lParam);
            if (mmi) {
                const float scale = tools3000::core::dpi::scaleForWindow(hwnd);
                mmi->ptMinTrackSize.x = tools3000::core::dpi::scaleMetric(MinWidth, scale);
                mmi->ptMinTrackSize.y = tools3000::core::dpi::scaleMetric(MinHeight, scale);
            }
            return 0;
        }

        default:
            return DefWindowProcW(hwnd, msg, wParam, lParam);
    }
}

}  // namespace tools3000::ui
