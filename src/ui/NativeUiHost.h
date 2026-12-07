#pragma once
// ─────────────────────────────────────────────────────────────────────────────
// NativeUiHost.h — Tools3000_NativeUi.dll C++ 宿主控制器（SearchWindow + TrayWindow）
// ─────────────────────────────────────────────────────────────────────────────

#ifndef TOOLS3000_UI_NATIVEUIHOST_H
#define TOOLS3000_UI_NATIVEUIHOST_H

#include "ui/NativeUiFfi.h"

#include <windows.h>
#include <atomic>
#include <cstdint>
#include <functional>
#include <mutex>
#include <string>
#include <utility>

namespace tools3000::ui {

class NativeUiHost {
public:
    static NativeUiHost& instance();

    /// 尝试延迟加载并初始化 Tools3000_NativeUi.dll（幂等；缺失时返回 false，自动回退旧路径）
    bool ensureLoaded();
    bool isAvailable() noexcept;
    void shutdown();

    /// 同步深浅色主题、动态强调色与 16 语种至 Slint 运行时
    void syncAppearance();

    // ── SearchWindow 宿主接口 ──
    bool showSearch(const std::string& folderScopeOverride, bool hasFolderScopeOverride);
    void hideSearch();
    void minimizeSearch();
    bool isSearchVisible() const noexcept;
    bool isSearchMinimized() const noexcept;
    bool isSearchForeground() const noexcept;
    bool isSearchMaximized() const noexcept;
    bool isSearchPinned() const noexcept;
    void setSearchMaximized(bool maximized);
    void setSearchPinned(bool pinned);
    void focusSearchInput();
    void applySearchFolderScope(const std::string& folderPath);
    HWND getSearchHwnd() const noexcept;
    std::pair<int, int> getSearchWindowSize() const;

    // ── TrayWindow 宿主接口 ──
    bool showTray(int anchorX, int anchorY);
    void hideTray();
    bool isTrayVisible() const noexcept;
    HWND getTrayHwnd() const noexcept;
    void refreshTrayState();

    // ── QuickTranslate 宿主接口 ──
    using TranslateActionHandler = std::function<void(const std::string& type, const std::string& arg)>;
    void setQuickTranslateActionHandler(TranslateActionHandler handler);
    bool presentQuickTranslate(const std::string& stateJsonUtf8);
    void hideQuickTranslate();
    bool isQuickTranslateVisible() const noexcept;
    HWND getQuickTranslateHwnd() const noexcept;

    // ── FileLocksmith 独立进程阻塞接口 ──
    bool runFileLocksmithBlocking(const std::wstring& targetPath, int& outExitCode);

private:
    NativeUiHost() = default;
    ~NativeUiHost();
    NativeUiHost(const NativeUiHost&) = delete;
    NativeUiHost& operator=(const NativeUiHost&) = delete;

    static void onNativeActionStatic(void* userData, const char* actionJsonUtf8);
    void handleNativeAction(const std::string& actionJson);
    void handleSearchAction(const std::string& type, const std::string& rawJson);
    void handleTrayAction(const std::string& type, const std::string& rawJson);
    void executeSearchQueryAsync(const std::string& query, const std::string& category, const std::string& folderScope);
    void refreshSearchHistoryAsync();

    mutable std::mutex m_mutex;
    NativeUiDllApi m_api{};
    std::atomic<bool> m_initialized{false};
    std::atomic<bool> m_loadAttempted{false};
    std::atomic<uint64_t> m_searchReqSeq{0};
    std::string m_currentQuery;
    std::string m_currentCategory = "all";
    std::string m_currentFolderScope;
    std::string m_currentSortField = "relevance";
    bool m_currentSortDesc = false;
    bool m_eventPusherRegistered = false;
    std::atomic<uint64_t> m_lastSearchShowTick{0};
    TranslateActionHandler m_translateActionHandler;
};

}  // namespace tools3000::ui

#endif  // TOOLS3000_UI_NATIVEUIHOST_H
