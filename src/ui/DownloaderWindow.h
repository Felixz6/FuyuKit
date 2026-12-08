#pragma once

#ifndef TOOLS3000_UI_DOWNLOADERWINDOW_H
#define TOOLS3000_UI_DOWNLOADERWINDOW_H

#include "ui/WebViewEnvironmentManager.h"
#include "ui/WebViewSuspend.h"

#include <windows.h>
#include <wrl/client.h>

#include <atomic>
#include <cstdint>
#include <string>
#include <unordered_map>

struct ICoreWebView2;
struct ICoreWebView2Controller;
struct ICoreWebView2Environment;

namespace tools3000::ui {

class DownloaderWindow {
public:
    static DownloaderWindow& instance();

    HWND hwnd() const { return m_hwnd; }

    void show(HINSTANCE hInstance = nullptr);
    void showWithHandoff(const std::string& handoffPayloadJson, HINSTANCE hInstance = nullptr);
    void toggle(HINSTANCE hInstance = nullptr);
    void hide();
    void destroy();

    bool isVisible() const;
    bool isMaximized() const;

    void minimize();
    void toggleMaximize();
    void close();
    void dragMove();
    void startResize(const std::string& edge);
    void showSystemMenu(int screenX = -1, int screenY = -1);

    void pushEventToFrontend(const std::string& eventName, const std::string& dataJson);

private:
    DownloaderWindow() = default;
    DownloaderWindow(const DownloaderWindow&) = delete;
    DownloaderWindow& operator=(const DownloaderWindow&) = delete;

    bool createWindow(HINSTANCE hInstance);
    void initializeWebView2();
    void onWebView2Ready();
    void smoothPresent();
    void flushPendingEvents();
    std::string getUIEntryUrl() const;
    void persistGeometry();
    void ensureEnvironmentLostListener();
    void unregisterEnvironmentLostListener();
    void resetZombieWebView(bool rebuildEnvironment, bool showAfterRebuild, const char* reason);
    bool tryResumeWebViewOrRecover(const char* trigger);
    void requestSuspendWebViewOrRecover(const char* trigger);

    static LRESULT CALLBACK windowProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);

    static constexpr UINT_PTR IDT_IDLE_DESTROY = 4201;
    static constexpr UINT_PTR IDT_COLD_SHOW_FALLBACK = 4202;
    static constexpr UINT IDLE_DESTROY_MS = 1800000;
    static constexpr UINT COLD_SHOW_FALLBACK_MS = 180;
    static constexpr int BaseWidth = 1040;
    static constexpr int BaseHeight = 680;
    static constexpr int MinWidth = 780;
    static constexpr int MinHeight = 520;

    HINSTANCE m_hInstance = nullptr;
    HWND m_hwnd = nullptr;
    std::atomic<bool> m_visible{false};
    std::atomic<bool> m_minimized{false};
    std::atomic<bool> m_webViewReady{false};
    std::atomic<bool> m_webViewInitializing{false};
    std::atomic<bool> m_showWhenReady{false};
    std::atomic<uint64_t> m_generation{0};
    bool m_resettingWebView = false;
    uint64_t m_envLostListenerId = 0;

    Microsoft::WRL::ComPtr<ICoreWebView2Environment> m_environment;
    Microsoft::WRL::ComPtr<ICoreWebView2Controller> m_controller;
    Microsoft::WRL::ComPtr<ICoreWebView2> m_webView;
    WebViewEnvironmentManager::SurfaceLease m_envLease;
    WebViewSuspendController m_suspendController;
    std::unordered_map<std::string, std::string> m_pendingEvents;
};

} // namespace tools3000::ui

#endif // TOOLS3000_UI_DOWNLOADERWINDOW_H
