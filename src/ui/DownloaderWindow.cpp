#include "ui/DownloaderWindow.h"

#include "../resource.h"
#include "core/config/ConfigManager.h"
#include "core/events/MainThreadDispatcher.h"
#include "core/ipc/MessageBridge.h"
#include "core/logger/Logger.h"
#include "core/utils/DpiUtils.h"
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

#include <filesystem>
#include <fstream>
#include <nlohmann/json.hpp>
#include <utility>

#pragma comment(lib, "dwmapi.lib")
#pragma comment(lib, "comctl32.lib")

using namespace Microsoft::WRL;

namespace tools3000::ui {

namespace {

constexpr const wchar_t* kDownloaderWindowClass = L"Tools3000_DownloaderWindow";

bool isDownloaderDarkTheme() {
    const std::string theme = tools3000::core::ConfigManager::instance().get<std::string>("/general/theme", "dark");
    if (theme == "light") return false;
    if (theme == "dark") return true;
    return tools3000::core::WinUtils::isSystemDarkMode();
}

std::wstring resolveDownloaderWindowTitle() {
    return tools3000::core::isUiLanguageChinese() ? L"FuyuKit 下载管理器" : L"FuyuKit Download Manager";
}

LRESULT CALLBACK DownloaderWebViewResizeSubclassProc(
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

void hookDownloaderChildWindows(HWND parentHwnd) {
    if (!parentHwnd || !IsWindow(parentHwnd)) return;
    EnumChildWindows(parentHwnd, [](HWND child, LPARAM lParam) -> BOOL {
        SetWindowSubclass(child, DownloaderWebViewResizeSubclassProc, 1003, static_cast<DWORD_PTR>(lParam));
        return TRUE;
    }, reinterpret_cast<LPARAM>(parentHwnd));
}

} // namespace

DownloaderWindow& DownloaderWindow::instance() {
    static DownloaderWindow inst;
    return inst;
}

void DownloaderWindow::show(HINSTANCE hInstance) {
    tools3000::core::TraceId::Scope scope;
    if (hInstance) m_hInstance = hInstance;
    else if (!m_hInstance) m_hInstance = GetModuleHandleW(nullptr);

    if (m_hwnd && IsWindow(m_hwnd)) {
        KillTimer(m_hwnd, IDT_IDLE_DESTROY);
        const std::wstring title = resolveDownloaderWindowTitle();
        SetWindowTextW(m_hwnd, title.c_str());

        if (m_webViewReady && m_webView && m_controller) {
            smoothPresent();
        } else {
            m_showWhenReady = true;
            SetTimer(m_hwnd, IDT_COLD_SHOW_FALLBACK, COLD_SHOW_FALLBACK_MS, nullptr);
            if (m_webView) {
                (void)tryResumeWebViewOrRecover("downloader_show_resume");
            } else if (!m_webViewInitializing) {
                initializeWebView2();
            }
        }
        return;
    }

    m_showWhenReady = true;
    if (!createWindow(m_hInstance)) {
        m_showWhenReady = false;
        return;
    }
    SetTimer(m_hwnd, IDT_COLD_SHOW_FALLBACK, COLD_SHOW_FALLBACK_MS, nullptr);
    initializeWebView2();
}

void DownloaderWindow::showWithHandoff(const std::string& handoffPayloadJson, HINSTANCE hInstance) {
    const std::string payload = "{\"type\":\"event\",\"event\":\"downloader:browserHandoff\",\"data\":" +
        (handoffPayloadJson.empty() ? std::string("{}") : handoffPayloadJson) + "}";
    m_pendingEvents["downloader:browserHandoff"] = payload;
    show(hInstance);
    if (m_webViewReady && m_webView && isVisible() && !m_minimized.load()) {
        flushPendingEvents();
    }
}

void DownloaderWindow::toggle(HINSTANCE hInstance) {
    if (isVisible() && !m_minimized.load()) {
        hide();
    } else {
        show(hInstance);
    }
}

void DownloaderWindow::hide() {
    if (!m_hwnd || !IsWindow(m_hwnd)) return;
    persistGeometry();
    m_visible = false;
    m_minimized = false;
    m_showWhenReady = false;
    KillTimer(m_hwnd, IDT_COLD_SHOW_FALLBACK);
    if (m_controller) {
        m_controller->put_IsVisible(FALSE);
    }
    ShowWindow(m_hwnd, SW_HIDE);
    if (m_webView && m_webViewReady) {
        requestSuspendWebViewOrRecover("downloader_hide_suspend");
    }
    SetTimer(m_hwnd, IDT_IDLE_DESTROY, IDLE_DESTROY_MS, nullptr);
}

void DownloaderWindow::destroy() {
    unregisterEnvironmentLostListener();
    ++m_generation;
    m_visible = false;
    m_minimized = false;
    m_webViewReady = false;
    m_webViewInitializing = false;
    m_showWhenReady = false;
    m_pendingEvents.clear();

    tools3000::core::MessageBridge::instance().unregisterEventPusher("downloader");

    if (m_controller) {
        m_controller->Close();
        m_controller.Reset();
    }
    m_webView.Reset();
    m_environment.Reset();
    m_envLease.reset();
    m_suspendController.reset();

    if (m_hwnd && IsWindow(m_hwnd)) {
        KillTimer(m_hwnd, IDT_IDLE_DESTROY);
        KillTimer(m_hwnd, IDT_COLD_SHOW_FALLBACK);
        DestroyWindow(m_hwnd);
    }
    m_hwnd = nullptr;
    tools3000::core::WinUtils::trimWorkingSet();
}

bool DownloaderWindow::isVisible() const {
    return m_visible.load() && m_hwnd && IsWindow(m_hwnd) && IsWindowVisible(m_hwnd);
}

bool DownloaderWindow::isMaximized() const {
    return m_hwnd && IsWindow(m_hwnd) && IsZoomed(m_hwnd);
}

void DownloaderWindow::minimize() {
    if (!m_hwnd || !IsWindow(m_hwnd)) return;
    m_minimized = true;
    ShowWindow(m_hwnd, SW_MINIMIZE);
}

void DownloaderWindow::toggleMaximize() {
    if (!m_hwnd || !IsWindow(m_hwnd)) return;
    ShowWindow(m_hwnd, IsZoomed(m_hwnd) ? SW_RESTORE : SW_MAXIMIZE);
}

void DownloaderWindow::close() {
    hide();
}

void DownloaderWindow::dragMove() {
    if (!m_hwnd || !IsWindow(m_hwnd)) return;
    ReleaseCapture();
    SendMessageW(m_hwnd, WM_NCLBUTTONDOWN, HTCAPTION, 0);
}

void DownloaderWindow::startResize(const std::string& edge) {
    if (!m_hwnd || !IsWindow(m_hwnd) || IsZoomed(m_hwnd)) return;
    WPARAM sc = 0;
    if (edge == "left") sc = SC_SIZE + WMSZ_LEFT;
    else if (edge == "right") sc = SC_SIZE + WMSZ_RIGHT;
    else if (edge == "top") sc = SC_SIZE + WMSZ_TOP;
    else if (edge == "bottom") sc = SC_SIZE + WMSZ_BOTTOM;
    else if (edge == "topLeft") sc = SC_SIZE + WMSZ_TOPLEFT;
    else if (edge == "topRight") sc = SC_SIZE + WMSZ_TOPRIGHT;
    else if (edge == "bottomLeft") sc = SC_SIZE + WMSZ_BOTTOMLEFT;
    else if (edge == "bottomRight") sc = SC_SIZE + WMSZ_BOTTOMRIGHT;
    if (sc != 0) {
        ReleaseCapture();
        SendMessageW(m_hwnd, WM_SYSCOMMAND, sc, 0);
    }
}

void DownloaderWindow::showSystemMenu(int screenX, int screenY) {
    if (!m_hwnd || !IsWindow(m_hwnd)) return;
    HMENU hMenu = GetSystemMenu(m_hwnd, FALSE);
    if (!hMenu) return;
    POINT pt{};
    if (screenX >= 0 && screenY >= 0) {
        pt.x = screenX;
        pt.y = screenY;
    } else {
        GetCursorPos(&pt);
    }
    const UINT cmd = TrackPopupMenu(
        hMenu, TPM_RETURNCMD | TPM_RIGHTBUTTON, pt.x, pt.y, 0, m_hwnd, nullptr);
    if (cmd != 0) {
        PostMessageW(m_hwnd, WM_SYSCOMMAND, cmd, 0);
    }
}

void DownloaderWindow::pushEventToFrontend(const std::string& eventName, const std::string& dataJson) {
    tools3000::core::MainThreadDispatcher::instance().post([this, eventName, dataJson]() {
        const std::string payload = "{\"type\":\"event\",\"event\":\"" + eventName + "\",\"data\":" + dataJson + "}";
        if (!m_webView || !m_webViewReady || !isVisible() || m_minimized.load()) {
            m_pendingEvents[eventName] = payload;
            return;
        }
        const std::wstring msg = tools3000::core::WinUtils::utf8ToWstring(payload);
        m_webView->PostWebMessageAsString(msg.c_str());
    });
}

void DownloaderWindow::flushPendingEvents() {
    if (!m_webView || !m_webViewReady) return;
    auto pending = std::move(m_pendingEvents);
    m_pendingEvents.clear();
    for (const auto& kv : pending) {
        const std::wstring msg = tools3000::core::WinUtils::utf8ToWstring(kv.second);
        m_webView->PostWebMessageAsString(msg.c_str());
    }
}

void DownloaderWindow::smoothPresent() {
    if (!m_hwnd || !IsWindow(m_hwnd)) return;
    KillTimer(m_hwnd, IDT_COLD_SHOW_FALLBACK);
    KillTimer(m_hwnd, IDT_IDLE_DESTROY);

    if (m_webView) {
        (void)tryResumeWebViewOrRecover("downloader_present_resume");
    }
    if (m_controller) {
        RECT bounds{};
        GetClientRect(m_hwnd, &bounds);
        m_controller->put_Bounds(bounds);
        m_controller->put_IsVisible(TRUE);
    }
    if (IsIconic(m_hwnd)) {
        ShowWindow(m_hwnd, SW_RESTORE);
    } else {
        ShowWindow(m_hwnd, SW_SHOW);
    }
    (void)tools3000::core::WinUtils::activateWindowForeground(m_hwnd);
    m_visible = true;
    m_minimized = false;
    flushPendingEvents();
}

void DownloaderWindow::persistGeometry() {
    if (!m_hwnd || !IsWindow(m_hwnd) || IsIconic(m_hwnd) || IsZoomed(m_hwnd)) return;
    RECT rc{};
    if (!GetWindowRect(m_hwnd, &rc)) return;
    const int w = rc.right - rc.left;
    const int h = rc.bottom - rc.top;
    if (w < MinWidth || h < MinHeight) return;

    nlohmann::json patch = {
        {"downloader", {
            {"windowX", rc.left},
            {"windowY", rc.top},
            {"windowWidth", w},
            {"windowHeight", h},
        }}
    };
    tools3000::core::ConfigManager::instance().mergePatch(patch, "/downloader");
}

bool DownloaderWindow::createWindow(HINSTANCE hInstance) {
    m_suspendController.reset();

    const HMONITOR monitor = tools3000::core::dpi::activeMonitor();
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
    wc.lpszClassName = kDownloaderWindowClass;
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
    const int margin = tools3000::core::dpi::scaleMetric(24, scale);
    targetSize = tools3000::core::dpi::fitSizeToWorkArea(targetSize, work, margin);
    const int x = work.left + (work.right - work.left - targetSize.cx) / 2;
    const int y = work.top + (work.bottom - work.top - targetSize.cy) / 2;

    const std::wstring title = resolveDownloaderWindowTitle();
    m_hwnd = CreateWindowExW(
        WS_EX_APPWINDOW,
        kDownloaderWindowClass,
        title.c_str(),
        WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN,
        x, y, targetSize.cx, targetSize.cy,
        nullptr, nullptr, hInstance, this);

    if (!m_hwnd) {
        LOG_ERROR("DownloaderWindow: CreateWindowExW failed, error={}", GetLastError());
        return false;
    }

    MARGINS margins = {1, 1, 1, 1};
    DwmExtendFrameIntoClientArea(m_hwnd, &margins);
    SetWindowPos(m_hwnd, nullptr, 0, 0, 0, 0,
                 SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_FRAMECHANGED);

    const int radius = static_cast<int>(12 * scale);
    tools3000::core::WinUtils::applyUniversalRoundedCorners(m_hwnd, targetSize.cx, targetSize.cy, radius);
    tools3000::core::WinUtils::setWindowAppUserModelId(m_hwnd, L"Felixz6.FuyuKit");
    return true;
}

void DownloaderWindow::ensureEnvironmentLostListener() {
    if (m_envLostListenerId != 0) return;
    m_envLostListenerId = WebViewEnvironmentManager::instance().registerEnvironmentLostListener(
        [this](uint64_t /*lostGen*/) {
            if (!m_hwnd || !IsWindow(m_hwnd)) return;
            if (!m_controller && !m_webView && !m_webViewInitializing) return;
            const bool wantVisible = isVisible() || m_showWhenReady;
            resetZombieWebView(false, wantVisible, "downloader_environment_lost");
        });
}

void DownloaderWindow::unregisterEnvironmentLostListener() {
    if (m_envLostListenerId != 0) {
        WebViewEnvironmentManager::instance().unregisterEnvironmentLostListener(m_envLostListenerId);
        m_envLostListenerId = 0;
    }
}

void DownloaderWindow::resetZombieWebView(bool rebuildEnvironment, bool showAfterRebuild, const char* reason) {
    if (m_resettingWebView) return;
    m_resettingWebView = true;
    m_suspendController.abandon();
    ++m_generation;
    tools3000::core::MessageBridge::instance().unregisterEventPusher("downloader");
    m_webViewReady = false;
    m_webViewInitializing = false;
    if (m_controller) {
        m_controller->Close();
        m_controller.Reset();
    }
    m_webView.Reset();
    m_environment.Reset();
    m_envLease.reset();
    if (rebuildEnvironment) {
        WebViewEnvironmentManager::instance().invalidateEnvironment(0, reason ? reason : "downloader_reset");
    }
    m_resettingWebView = false;
    if (showAfterRebuild && m_hwnd && IsWindow(m_hwnd)) {
        m_showWhenReady = true;
        initializeWebView2();
    }
}

bool DownloaderWindow::tryResumeWebViewOrRecover(const char* trigger) {
    if (!m_webView) return false;
    const HRESULT hr = m_suspendController.resume(m_webView.Get(), "downloader");
    if (WebViewEnvironmentManager::isInvalidStateHresult(hr)) {
        const bool wantVisible = isVisible() || m_showWhenReady;
        if (wantVisible) m_showWhenReady = true;
        resetZombieWebView(true, wantVisible, trigger ? trigger : "downloader_resume_invalid_state");
        return false;
    }
    return true;
}

void DownloaderWindow::requestSuspendWebViewOrRecover(const char* trigger) {
    if (!m_webView) return;
    const HRESULT hr = m_suspendController.requestSuspend(m_webView.Get(), "downloader");
    if (WebViewEnvironmentManager::isInvalidStateHresult(hr)) {
        resetZombieWebView(true, false, trigger ? trigger : "downloader_suspend_invalid_state");
    }
}

std::string DownloaderWindow::getUIEntryUrl() const {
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
                return url + "/?downloader=1";
            }
        }
    }
    return "https://tools3000.local/index.html?downloader=1";
}

void DownloaderWindow::initializeWebView2() {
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
                LOG_ERROR("DownloaderWindow: acquire WebView2 environment failed, hr=0x{:08X}",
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
                            LOG_ERROR("DownloaderWindow: CreateCoreWebView2Controller failed, hr=0x{:08X}",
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

void DownloaderWindow::onWebView2Ready() {
    if (!m_webView || !m_controller) return;
    const uint64_t generation = m_generation.load();
    WebViewEnvironmentManager::applyReducedGpuFlagIfNeeded(m_webView.Get());

    ComPtr<ICoreWebView2Controller2> controller2;
    if (SUCCEEDED(m_controller.As(&controller2)) && controller2) {
        const COLORREF bg = isDownloaderDarkTheme() ? RGB(15, 23, 42) : RGB(248, 250, 252);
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
        "downloader",
        [this](const std::string& eventName, const nlohmann::json& data) {
            tools3000::core::MainThreadDispatcher::instance().post([this, eventName, data]() {
                const nlohmann::json envelope = {
                    {"type", "event"}, {"event", eventName}, {"data", data}
                };
                const std::string payload = envelope.dump(-1, ' ', false, nlohmann::json::error_handler_t::replace);
                if (!m_webView || !m_webViewReady || !isVisible() || m_minimized.load()) {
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
                    if (m_webView) requestSuspendWebViewOrRecover("downloader_nav_hidden_suspend");
                } else {
                    flushPendingEvents();
                }
                return S_OK;
            }).Get(),
        nullptr);

    m_webView->Navigate(wUrl.c_str());
    hookDownloaderChildWindows(m_hwnd);
}

LRESULT CALLBACK DownloaderWindow::windowProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    auto* self = reinterpret_cast<DownloaderWindow*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    LRESULT ncResult = 0;
    if (tools3000::core::WinUtils::handleFramelessNonClientMessage(hwnd, msg, wParam, lParam, ncResult)) {
        return ncResult;
    }
    if (KeyboardPipeline::filterWindowMessage(hwnd, msg, wParam, lParam)) {
        return 0;
    }

    switch (msg) {
        case WM_CREATE: {
            auto* cs = reinterpret_cast<CREATESTRUCTW*>(lParam);
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(cs->lpCreateParams));
            return 0;
        }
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
        case WM_GETMINMAXINFO: {
            auto* mmi = reinterpret_cast<MINMAXINFO*>(lParam);
            const float scale = tools3000::core::dpi::scaleForWindow(hwnd);
            mmi->ptMinTrackSize.x = tools3000::core::dpi::scaleMetric(MinWidth, scale);
            mmi->ptMinTrackSize.y = tools3000::core::dpi::scaleMetric(MinHeight, scale);
            return 0;
        }
        case WM_SIZE: {
            if (!self) return 0;
            if (wParam == SIZE_MINIMIZED) {
                self->m_minimized = true;
                return 0;
            }
            if (self->m_minimized.load()) {
                self->m_minimized = false;
                self->flushPendingEvents();
            }
            const bool maxState = (wParam == SIZE_MAXIMIZED || IsZoomed(hwnd));
            const int newW = LOWORD(lParam);
            const int newH = HIWORD(lParam);
            if (newW > 0 && newH > 0) {
                if (maxState) {
                    const DWM_WINDOW_CORNER_PREFERENCE noCorners = DWMWCP_DONOTROUND;
                    DwmSetWindowAttribute(hwnd, DWMWA_WINDOW_CORNER_PREFERENCE, &noCorners, sizeof(noCorners));
                } else {
                    const float scale = tools3000::core::dpi::scaleForWindow(hwnd);
                    tools3000::core::WinUtils::applyUniversalRoundedCorners(
                        hwnd, newW, newH, static_cast<int>(12 * scale));
                }
                if (self->m_controller) {
                    RECT bounds{0, 0, newW, newH};
                    self->m_controller->put_Bounds(bounds);
                }
            }
            nlohmann::json data = {{"isMaximized", maxState}};
            self->pushEventToFrontend("downloader:maximizedChanged", data.dump());
            return 0;
        }
        case WM_DPICHANGED: {
            if (self && lParam) {
                const auto* suggested = reinterpret_cast<const RECT*>(lParam);
                SetWindowPos(hwnd, nullptr, suggested->left, suggested->top,
                             suggested->right - suggested->left, suggested->bottom - suggested->top,
                             SWP_NOZORDER | SWP_NOACTIVATE);
                if (self->m_controller) {
                    syncWebViewDpi(self->m_controller.Get(), hwnd);
                }
            }
            return 0;
        }
        case WM_PAINT: {
            PAINTSTRUCT ps{};
            HDC hdc = BeginPaint(hwnd, &ps);
            const COLORREF bg = isDownloaderDarkTheme() ? RGB(15, 23, 42) : RGB(248, 250, 252);
            HBRUSH brush = CreateSolidBrush(bg);
            FillRect(hdc, &ps.rcPaint, brush);
            DeleteObject(brush);
            EndPaint(hwnd, &ps);
            return 0;
        }
        case WM_CLOSE: {
            if (self) {
                self->hide();
            }
            return 0;
        }
        default:
            return DefWindowProcW(hwnd, msg, wParam, lParam);
    }
}

} // namespace tools3000::ui
