// ─────────────────────────────────────────────────────────────────────────────
// NativeUiHost.cpp — Tools3000_NativeUi.dll C++ 宿主控制器实现（Search + Tray）
// ─────────────────────────────────────────────────────────────────────────────

#include "ui/NativeUiHost.h"

#include "core/config/ConfigManager.h"
#include "core/events/MainThreadDispatcher.h"
#include "core/ipc/MessageBridge.h"
#include "core/logger/Logger.h"
#include "core/utils/DpiUtils.h"
#include "core/utils/ThemeUtils.h"
#include "core/utils/WinUtils.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <unordered_set>

using json = nlohmann::json;

namespace tools3000::ui {

namespace {

constexpr const wchar_t* kNativeUiDllName = L"FuyuKit_NativeUi.dll";

std::filesystem::path locateNativeUiDll() {
    const auto exeDir = tools3000::core::WinUtils::getExeDirectory();
    const std::array<std::filesystem::path, 4> candidates = {
        exeDir / kNativeUiDllName,
        exeDir.parent_path() / kNativeUiDllName,
        exeDir.parent_path().parent_path() / L"src" / L"native_ui" / L"target" / L"release" / kNativeUiDllName,
        exeDir.parent_path().parent_path() / L"src" / L"native_ui" / L"target" / L"debug" / kNativeUiDllName,
    };
    std::error_code ec;
    for (const auto& p : candidates) {
        if (std::filesystem::is_regular_file(p, ec)) {
            return p;
        }
    }
    return {};
}

std::string formatFileSizeCompact(uint64_t bytes, bool isDir) {
    if (isDir) return {};
    char buf[32] = {};
    if (bytes < 1024) {
        std::snprintf(buf, sizeof(buf), "%llu B", static_cast<unsigned long long>(bytes));
    } else if (bytes < 1024ULL * 1024ULL) {
        std::snprintf(buf, sizeof(buf), "%.1f KB", static_cast<double>(bytes) / 1024.0);
    } else if (bytes < 1024ULL * 1024ULL * 1024ULL) {
        std::snprintf(buf, sizeof(buf), "%.1f MB", static_cast<double>(bytes) / (1024.0 * 1024.0));
    } else {
        std::snprintf(buf, sizeof(buf), "%.2f GB", static_cast<double>(bytes) / (1024.0 * 1024.0 * 1024.0));
    }
    return buf;
}

std::string formatFileTimeCompact(uint64_t fileTime100ns) {
    if (fileTime100ns == 0) return {};
    FILETIME ft{};
    ft.dwLowDateTime = static_cast<DWORD>(fileTime100ns & 0xFFFFFFFFULL);
    ft.dwHighDateTime = static_cast<DWORD>((fileTime100ns >> 32) & 0xFFFFFFFFULL);
    FILETIME localFt{};
    SYSTEMTIME st{};
    if (!FileTimeToLocalFileTime(&ft, &localFt) || !FileTimeToSystemTime(&localFt, &st)) {
        return {};
    }
    char buf[32] = {};
    std::snprintf(buf, sizeof(buf), "%04u-%02u-%02u %02u:%02u",
                  st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute);
    return buf;
}

std::string composeQueryWithCategory(const std::string& rawQuery, const std::string& category, const std::string& folderScope) {
    std::string q = rawQuery;
    if (!folderScope.empty() && q.find("parent:") == std::string::npos && q.find("path:") == std::string::npos) {
        q = "\"" + folderScope + "\\\" " + q;
    }
    std::string prefix;
    if (category == "app") prefix = "app:";
    else if (category == "bookmark") prefix = "b:";
    else if (category == "content") prefix = "content:";
    else if (category == "doc") prefix = "doc:";
    else if (category == "image") prefix = "pic:";
    else if (category == "video") prefix = "video:";
    else if (category == "audio") prefix = "audio:";
    else if (category == "archive") prefix = "archive:";
    else if (category == "code") prefix = "code:";
    else if (category == "folder") prefix = "folder:";

    if (!prefix.empty() && q.rfind(prefix, 0) != 0) {
        if (q.empty()) return prefix;
        return prefix + " " + q;
    }
    return q;
}

std::string accentIdToHex(const std::string& accentId) {
    if (tools3000::core::isValidHexColor(accentId)) return accentId;
    if (accentId == "mint" || accentId == "emerald") return "#10b981";
    if (accentId == "violet") return "#8b5cf6";
    if (accentId == "coral" || accentId == "rose") return "#f43f5e";
    if (accentId == "amber") return "#f59e0b";
    if (accentId == "cyan") return "#06b6d4";
    if (accentId == "fuyukawa") return "#e882a6";
    return "#3b82f6";
}

bool isProcessElevated() {
    HANDLE token = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token)) return false;
    TOKEN_ELEVATION elev{};
    DWORD cb = sizeof(elev);
    bool ok = GetTokenInformation(token, TokenElevation, &elev, sizeof(elev), &cb) != FALSE && elev.TokenIsElevated != 0;
    CloseHandle(token);
    return ok;
}

}  // namespace

NativeUiHost& NativeUiHost::instance() {
    static NativeUiHost inst;
    return inst;
}

NativeUiHost::~NativeUiHost() {
    shutdown();
}

bool NativeUiHost::ensureLoaded() {
    if (m_initialized.load(std::memory_order_acquire)) {
        return true;
    }
    std::lock_guard<std::mutex> lock(m_mutex);
    if (m_initialized.load(std::memory_order_acquire)) {
        return true;
    }
    if (m_loadAttempted.load(std::memory_order_acquire)) {
        return false;
    }
    m_loadAttempted.store(true, std::memory_order_release);

    const auto dllPath = locateNativeUiDll();
    if (dllPath.empty()) {
        LOG_INFO("NativeUiHost: FuyuKit_NativeUi.dll not found beside executable, falling back to legacy host");
        return false;
    }
    if (!m_api.load(dllPath.c_str())) {
        LOG_WARN("NativeUiHost: failed to load {}", tools3000::core::WinUtils::wstringToUtf8(dllPath.wstring()));
        return false;
    }

    const auto appDirUtf8 = tools3000::core::WinUtils::wstringToUtf8(
        tools3000::core::WinUtils::getExeDirectory().wstring());
    if (m_api.init(appDirUtf8.c_str(), &NativeUiHost::onNativeActionStatic, this) == 0) {
        LOG_WARN("NativeUiHost: t3k_native_ui_init failed");
        m_api.unload();
        return false;
    }

    m_initialized.store(true, std::memory_order_release);
    if (!m_eventPusherRegistered) {
        m_eventPusherRegistered = true;
        tools3000::core::MessageBridge::instance().registerEventPusher(
            "slint_native_ui",
            [this](const std::string& eventName, const json&) {
                if (eventName == "appearance.changed" || eventName == "theme.changed" ||
                    eventName == "language.changed" || eventName == "config.changed") {
                    syncAppearance();
                } else if (eventName == "plugin.stateChanged" || eventName == "update.statusChanged" ||
                           eventName == "capture.pinGroupChanged") {
                    if (isTrayVisible()) {
                        refreshTrayState();
                    }
                }
            });
    }
    syncAppearance();
    LOG_INFO("NativeUiHost: loaded FuyuKit_NativeUi.dll successfully");
    return true;
}

bool NativeUiHost::isAvailable() noexcept {
    if (m_initialized.load(std::memory_order_acquire)) return true;
    return ensureLoaded();
}

void NativeUiHost::shutdown() {
    if (m_eventPusherRegistered) {
        tools3000::core::MessageBridge::instance().unregisterEventPusher("slint_native_ui");
        m_eventPusherRegistered = false;
    }
    std::lock_guard<std::mutex> lock(m_mutex);
    if (m_initialized.exchange(false, std::memory_order_acq_rel)) {
        if (m_api.shutdown) {
            m_api.shutdown();
        }
        m_api.unload();
    }
}

void NativeUiHost::syncAppearance() {
    if (!m_initialized.load(std::memory_order_acquire) || !m_api.setAppearance) return;
    auto& cfg = tools3000::core::ConfigManager::instance();
    const bool dark = tools3000::core::NativeThemePalette::isEffectiveDarkMode();
    const std::string accentId = cfg.get<std::string>("/general/accentColor", "blue");
    const std::string lang = cfg.get<std::string>("/general/language", "zh-CN");

    json payload = {
        {"dark", dark},
        {"accentId", accentId},
        {"accentHex", accentIdToHex(accentId)},
        {"language", lang},
    };
    const std::string dumped = payload.dump();
    m_api.setAppearance(dumped.c_str());
}

// ── SearchWindow 宿主实现 ────────────────────────────────────────────────────

bool NativeUiHost::showSearch(const std::string& folderScopeOverride, bool hasFolderScopeOverride) {
    if (!ensureLoaded()) return false;
    syncAppearance();

    auto& cfg = tools3000::core::ConfigManager::instance();
    const int baseW = cfg.get<int>("/search/windowWidth", 920);
    const int baseH = cfg.get<int>("/search/windowHeight", 620);
    const bool maximized = cfg.get<bool>("/search/windowMaximized", false);
    const bool pinned = cfg.get<bool>("/search/windowPinned", false);

    POINT cursorPt{};
    GetCursorPos(&cursorPt);
    HMONITOR mon = MonitorFromPoint(cursorPt, MONITOR_DEFAULTTONEAREST);
    MONITORINFO mi{};
    mi.cbSize = sizeof(mi);
    GetMonitorInfoW(mon, &mi);
    const UINT dpi = tools3000::core::dpi::effectiveDpiForMonitor(mon);
    const float scale = static_cast<float>(dpi) / 96.0f;
    const int physW = static_cast<int>(std::lround(baseW * scale));
    const int physH = static_cast<int>(std::lround(baseH * scale));
    const int workW = mi.rcWork.right - mi.rcWork.left;
    const int workH = mi.rcWork.bottom - mi.rcWork.top;
    const int x = mi.rcWork.left + std::max(0, (workW - physW) / 2);
    const int y = mi.rcWork.top + std::max(0, (workH - physH) / 2);

    if (hasFolderScopeOverride) {
        m_currentFolderScope = folderScopeOverride;
    }

    tools3000::core::MessageBridge::instance().handleMessage(
        R"({"id":0,"method":"search.windowShown","params":{}})");

    json showPayload = {
        {"x", x},
        {"y", y},
        {"width", physW},
        {"height", physH},
        {"maximized", maximized},
        {"pinned", pinned},
        {"folderScope", m_currentFolderScope},
        {"focusInput", true},
    };
    const std::string dumped = showPayload.dump();
    m_lastSearchShowTick.store(GetTickCount64(), std::memory_order_release);
    const bool ok = (m_api.searchShow(dumped.c_str()) != 0);
    if (ok) {
        if (HWND existing = getSearchHwnd(); existing && IsWindow(existing)) {
            if (IsIconic(existing)) {
                ShowWindow(existing, SW_RESTORE);
            }
            (void)tools3000::core::WinUtils::activateWindowForeground(existing);
        }
        refreshSearchHistoryAsync();
        executeSearchQueryAsync(m_currentQuery, m_currentCategory, m_currentFolderScope);
    }
    return ok;
}

void NativeUiHost::hideSearch() {
    if (!m_initialized.load(std::memory_order_acquire) || !m_api.searchHide) return;
    m_api.searchHide();
    tools3000::core::MessageBridge::instance().handleMessage(
        R"({"id":0,"method":"search.windowHidden","params":{}})");
}

void NativeUiHost::minimizeSearch() {
    if (m_initialized.load(std::memory_order_acquire) && m_api.searchMinimize) {
        m_api.searchMinimize();
    }
}

bool NativeUiHost::isSearchVisible() const noexcept {
    return m_initialized.load(std::memory_order_acquire) && m_api.searchIsVisible &&
           m_api.searchIsVisible() != 0;
}

bool NativeUiHost::isSearchMinimized() const noexcept {
    return m_initialized.load(std::memory_order_acquire) && m_api.searchIsMinimized &&
           m_api.searchIsMinimized() != 0;
}

bool NativeUiHost::isSearchForeground() const noexcept {
    return m_initialized.load(std::memory_order_acquire) && m_api.searchIsForeground &&
           m_api.searchIsForeground() != 0;
}

bool NativeUiHost::isSearchMaximized() const noexcept {
    return m_initialized.load(std::memory_order_acquire) && m_api.searchIsMaximized &&
           m_api.searchIsMaximized() != 0;
}

bool NativeUiHost::isSearchPinned() const noexcept {
    return m_initialized.load(std::memory_order_acquire) && m_api.searchIsPinned &&
           m_api.searchIsPinned() != 0;
}

void NativeUiHost::setSearchMaximized(bool maximized) {
    if (m_initialized.load(std::memory_order_acquire) && m_api.searchSetMaximized) {
        m_api.searchSetMaximized(maximized ? 1 : 0);
    }
}

void NativeUiHost::setSearchPinned(bool pinned) {
    if (m_initialized.load(std::memory_order_acquire) && m_api.searchSetPinned) {
        m_api.searchSetPinned(pinned ? 1 : 0);
    }
}

void NativeUiHost::focusSearchInput() {
    if (m_initialized.load(std::memory_order_acquire) && m_api.searchFocusInput) {
        m_api.searchFocusInput();
    }
}

void NativeUiHost::applySearchFolderScope(const std::string& folderPath) {
    m_currentFolderScope = folderPath;
    if (m_initialized.load(std::memory_order_acquire) && m_api.searchSetState) {
        json st = {{"folderScope", folderPath}};
        const std::string dumped = st.dump();
        m_api.searchSetState(dumped.c_str());
    }
}

HWND NativeUiHost::getSearchHwnd() const noexcept {
    if (!m_initialized.load(std::memory_order_acquire) || !m_api.searchGetHwnd) return nullptr;
    return reinterpret_cast<HWND>(m_api.searchGetHwnd());
}

std::pair<int, int> NativeUiHost::getSearchWindowSize() const {
    if (m_initialized.load(std::memory_order_acquire) && m_api.searchGetRect) {
        int32_t x = 0, y = 0, w = 0, h = 0;
        if (m_api.searchGetRect(&x, &y, &w, &h) != 0 && w > 0 && h > 0) {
            return {w, h};
        }
    }
    auto& cfg = tools3000::core::ConfigManager::instance();
    return {cfg.get<int>("/search/windowWidth", 920), cfg.get<int>("/search/windowHeight", 620)};
}

void NativeUiHost::executeSearchQueryAsync(
    const std::string& query,
    const std::string& category,
    const std::string& folderScope) {
    const uint64_t seq = ++m_searchReqSeq;
    const std::string backendQuery = composeQueryWithCategory(query, category, folderScope);
    const auto started = std::chrono::steady_clock::now();

    json req = {
        {"id", seq},
        {"method", "search.query"},
        {"params", {
            {"query", backendQuery},
            {"limit", 500},
            {"sortBy", m_currentSortField},
            {"sortDesc", m_currentSortDesc},
        }},
    };

    tools3000::core::MessageBridge::instance().handleMessageAsync(
        req.dump(),
        [this, seq, query, started](const std::string& respRaw) {
            if (seq != m_searchReqSeq.load(std::memory_order_acquire)) return;
            if (!m_initialized.load(std::memory_order_acquire) || !m_api.searchSetResults) return;

            const auto elapsedMs = std::chrono::duration_cast<std::chrono::milliseconds>(
                std::chrono::steady_clock::now() - started).count();

            json parsed = json::parse(respRaw, nullptr, false);
            const json& result = (parsed.is_object() && parsed.contains("result"))
                ? parsed["result"]
                : parsed;

            json outItems = json::array();
            if (result.is_object() && result.contains("results") && result["results"].is_array()) {
                for (const auto& r : result["results"]) {
                    if (!r.is_object()) continue;
                    const bool isDir = r.value("isDirectory", false);
                    const uint64_t sz = r.value("size", static_cast<uint64_t>(0));
                    const uint64_t modTime = r.contains("lastWriteTime")
                        ? r.value("lastWriteTime", static_cast<uint64_t>(0))
                        : r.value("modifiedTime", static_cast<uint64_t>(0));
                    std::string snippet;
                    if (r.contains("snippets") && r["snippets"].is_array() && !r["snippets"].empty()) {
                        const auto& s0 = r["snippets"][0];
                        if (s0.is_object()) {
                            snippet = s0.contains("lineContent") ? s0.value("lineContent", "") : s0.value("text", "");
                        } else if (s0.is_string()) {
                            snippet = s0.get<std::string>();
                        }
                    }
                    outItems.push_back({
                        {"name", r.value("name", "")},
                        {"path", r.value("path", "")},
                        {"directory", r.value("directory", "")},
                        {"isDirectory", isDir},
                        {"size", sz},
                        {"sizeText", formatFileSizeCompact(sz, isDir)},
                        {"modifiedText", formatFileTimeCompact(modTime)},
                        {"resultType", r.value("resultType", isDir ? "folder" : "file")},
                        {"ext", r.value("ext", "")},
                        {"snippet", snippet},
                        {"runCount", r.value("runCount", 0u)},
                    });
                }
            }

            json payload = {
                {"requestSeq", seq},
                {"query", query},
                {"items", std::move(outItems)},
                {"totalIndexedFiles", result.is_object() ? result.value("totalIndexed", static_cast<uint64_t>(0)) : 0ULL},
                {"elapsedMs", static_cast<uint64_t>(std::max<int64_t>(0, elapsedMs))},
                {"loading", false},
                {"serviceStarting", result.is_object() && result.value("serviceStarting", false)},
                {"serviceAvailable", !result.is_object() || result.value("serviceAvailable", true)},
                {"statusMessage", ""},
                {"progressPercent", -1},
            };
            const std::string dumped = payload.dump();
            m_api.searchSetResults(dumped.c_str());
        });
}

void NativeUiHost::refreshSearchHistoryAsync() {
    json req = {{"id", 0}, {"method", "search.getSearchHistory"}, {"params", json::object()}};
    tools3000::core::MessageBridge::instance().handleMessageAsync(
        req.dump(),
        [this](const std::string& respRaw) {
            if (!m_initialized.load(std::memory_order_acquire) || !m_api.searchSetState) return;
            json parsed = json::parse(respRaw, nullptr, false);
            const json& result = (parsed.is_object() && parsed.contains("result")) ? parsed["result"] : parsed;
            if (!result.is_object() || !result.contains("history") || !result["history"].is_array()) return;
            json hist = json::array();
            for (const auto& item : result["history"]) {
                if (item.is_object() && item.contains("search")) {
                    hist.push_back({
                        {"search", item.value("search", "")},
                        {"count", item.value("searchCount", 1)},
                    });
                }
            }
            json st = {{"history", std::move(hist)}};
            const std::string dumped = st.dump();
            m_api.searchSetState(dumped.c_str());
        });
}

// ── TrayWindow 宿主实现 ──────────────────────────────────────────────────────

bool NativeUiHost::showTray(int anchorX, int anchorY) {
    if (!ensureLoaded()) return false;
    syncAppearance();
    refreshTrayState();

    POINT pt{anchorX, anchorY};
    HMONITOR mon = MonitorFromPoint(pt, MONITOR_DEFAULTTONEAREST);
    MONITORINFO mi{};
    mi.cbSize = sizeof(mi);
    GetMonitorInfoW(mon, &mi);
    const UINT dpi = tools3000::core::dpi::effectiveDpiForMonitor(mon);

    json showPayload = {
        {"anchorX", anchorX},
        {"anchorY", anchorY},
        {"workLeft", mi.rcWork.left},
        {"workTop", mi.rcWork.top},
        {"workRight", mi.rcWork.right},
        {"workBottom", mi.rcWork.bottom},
        {"dpi", dpi},
    };
    const std::string dumped = showPayload.dump();
    return m_api.trayShow(dumped.c_str()) != 0;
}

void NativeUiHost::hideTray() {
    if (m_initialized.load(std::memory_order_acquire) && m_api.trayHide) {
        m_api.trayHide();
    }
}

bool NativeUiHost::isTrayVisible() const noexcept {
    return m_initialized.load(std::memory_order_acquire) && m_api.trayIsVisible &&
           m_api.trayIsVisible() != 0;
}

HWND NativeUiHost::getTrayHwnd() const noexcept {
    if (!m_initialized.load(std::memory_order_acquire) || !m_api.trayGetHwnd) return nullptr;
    return reinterpret_cast<HWND>(m_api.trayGetHwnd());
}

void NativeUiHost::refreshTrayState() {
    if (!m_initialized.load(std::memory_order_acquire) || !m_api.traySetState) return;
    auto& cfg = tools3000::core::ConfigManager::instance();
    auto& bridge = tools3000::core::MessageBridge::instance();

    std::unordered_set<std::string> activePlugins;
    try {
        json listRes = bridge.invokeHandler("plugins.getAll", json::object());
        const json* arr = listRes.is_array()
            ? &listRes
            : (listRes.is_object() && listRes.contains("plugins") && listRes["plugins"].is_array()
                ? &listRes["plugins"]
                : nullptr);
        if (arr) {
            for (const auto& p : *arr) {
                if (!p.is_object()) continue;
                const bool isAct = p.value("active", false) || p.value("enabled", false);
                if (isAct) {
                    activePlugins.insert(p.value("id", ""));
                }
            }
        }
    } catch (...) {
    }

    const bool isZh = cfg.get<std::string>("/ui/language", "zh-CN").rfind("zh", 0) == 0;
    struct ModuleDef {
        const char* id;
        const char* pluginId;
        const char* aliasId;
        const char* zh;
        const char* en;
        bool wide;
    };
    static constexpr std::array<ModuleDef, 13> kModules = {{
        {"capture", "capture", "", "截录屏", "Capture", false},
        {"clipboard", "clipboard", "", "剪贴板", "Clipboard", false},
        {"gesture", "gesture", "", "鼠标手势", "Gestures", false},
        {"text_expander", "text_expander", "textexpander", "文本扩展", "Snippets", false},
        {"window_manager", "window_manager", "windowmanager", "窗口管理", "Windows", false},
        {"keyboard_remapper", "keyboard_remapper", "keyboardremapper", "键位映射", "Remap", false},
        {"search", "search", "", "快速搜索", "Search", false},
        {"dialog_enhancer", "dialogenhancer", "dialog_enhancer", "弹窗增强", "Dialog", false},
        {"file_locksmith", "file_locksmith", "filelocksmith", "文件解锁", "Unlock", false},
        {"task_manager", "task_manager", "taskmanager", "任务管理", "Task Mgr", false},
        {"quick_look", "quick_look", "quicklook", "快速预览", "QuickLook", false},
        {"spotlight", "spotlight", "", "聚光灯", "Spotlight", false},
        {"remote_boost", "remote_boost", "", "远控输入增强", "Remote Input Boost", true},
    }};

    const bool remoteBoost = cfg.get<bool>("/remote/enabled", true);
    json modulesArr = json::array();
    int activeCount = 0;
    for (const auto& m : kModules) {
        bool active = false;
        if (std::string_view(m.id) == "remote_boost") {
            active = remoteBoost;
        } else {
            active = activePlugins.count(m.pluginId) > 0 ||
                     (m.aliasId[0] != '\0' && activePlugins.count(m.aliasId) > 0);
        }
        if (active) ++activeCount;
        modulesArr.push_back({
            {"id", m.id},
            {"pluginId", m.pluginId},
            {"label", isZh ? m.zh : m.en},
            {"subLabel", m.wide ? (isZh ? "防卡键 · 跨远控热键透传" : "Anti-stuck keys & remote relay") : ""},
            {"active", active},
            {"wide", m.wide},
        });
    }

    json state = {
        {"modules", std::move(modulesArr)},
        {"activeModuleCount", activeCount},
        {"totalModuleCount", static_cast<int>(kModules.size())},
        {"captureActive", activePlugins.count("capture") > 0},
        {"searchActive", activePlugins.count("search") > 0},
        {"clipboardActive", activePlugins.count("clipboard") > 0},
        {"remoteBoostActive", remoteBoost},
        {"elevated", isProcessElevated()},
        {"elevating", false},
        {"pendingRestart", false},
        {"updateBadgeVisible", false},
        {"updateStatus", "idle"},
        {"updateVersion", ""},
        {"updateProgress", 0},
        {"updateReadyToInstall", false},
        {"shortcutScreenshot", ""},
        {"shortcutRecording", ""},
        {"shortcutPinPaste", ""},
        {"shortcutSearch", ""},
        {"shortcutClipboard", ""},
        {"shortcutEmergencyFlush", ""},
        {"pinTotalCount", 0},
        {"pinAllHidden", false},
        {"pinGroups", json::array()},
    };

    try {
        json hotkeys = bridge.invokeHandler("hotkey.getAll", json::object());
        if (hotkeys.is_array()) {
            for (const auto& hk : hotkeys) {
                if (!hk.is_object()) continue;
                const std::string name = hk.value("name", "");
                const std::string sc = hk.value("shortcut", "");
                if (name == "Screenshot") {
                    state["shortcutScreenshot"] = sc;
                } else if (name == "Record") {
                    state["shortcutRecording"] = sc;
                } else if (name == "Pin Paste") {
                    state["shortcutPinPaste"] = sc;
                } else if (name == "Toggle Search") {
                    state["shortcutSearch"] = sc;
                } else if (name == "Toggle Clipboard") {
                    state["shortcutClipboard"] = sc;
                }
            }
        }
    } catch (...) {
    }

    try {
        json upd = bridge.invokeHandler("app.getUpdateState", json::object());
        if (upd.is_object()) {
            const bool hasUpdate = upd.value("hasUpdate", false);
            const bool dismissed = upd.value("dismissed", false);
            state["updateBadgeVisible"] = upd.value("badgeVisible", hasUpdate && !dismissed);
            state["updateStatus"] = upd.value("status", "idle");
            state["updateVersion"] = upd.value("latestVersion", "");
            state["updateProgress"] = upd.value("progress", 0);
            state["updateReadyToInstall"] = upd.value("readyToInstall", false);
        }
    } catch (...) {
    }

    try {
        json pins = bridge.invokeHandler("capture.pinGroupControl", {{"action", "status"}});
        if (pins.is_object()) {
            state["pinTotalCount"] = pins.value("totalCount", 0);
            state["pinAllHidden"] = pins.value("allHidden", false);
        }
    } catch (...) {
    }

    const std::string dumped = state.dump();
    m_api.traySetState(dumped.c_str());
}

// ── QuickTranslate 宿主实现 ──────────────────────────────────────────────────

void NativeUiHost::setQuickTranslateActionHandler(TranslateActionHandler handler) {
    std::lock_guard<std::mutex> lock(m_mutex);
    m_translateActionHandler = std::move(handler);
}

bool NativeUiHost::presentQuickTranslate(const std::string& stateJsonUtf8) {
    if (!ensureLoaded() || !m_api.translatePresent) return false;
    syncAppearance();
    return m_api.translatePresent(stateJsonUtf8.c_str()) != 0;
}

void NativeUiHost::hideQuickTranslate() {
    if (m_initialized.load(std::memory_order_acquire) && m_api.translateHide) {
        m_api.translateHide();
    }
}

bool NativeUiHost::isQuickTranslateVisible() const noexcept {
    return m_initialized.load(std::memory_order_acquire) && m_api.translateIsVisible &&
           m_api.translateIsVisible() != 0;
}

HWND NativeUiHost::getQuickTranslateHwnd() const noexcept {
    if (!m_initialized.load(std::memory_order_acquire) || !m_api.translateGetHwnd) return nullptr;
    return reinterpret_cast<HWND>(m_api.translateGetHwnd());
}

// ── FileLocksmith 独立进程阻塞实现（纯 Rust 句柄扫描 + Slint 液态玻璃弹窗） ──

bool NativeUiHost::runFileLocksmithBlocking(const std::wstring& targetPath, int& outExitCode) {
    const auto dllPath = locateNativeUiDll();
    if (dllPath.empty()) return false;
    NativeUiDllApi api{};
    if (!api.load(dllPath.c_str()) || !api.locksmithRunBlocking) {
        api.unload();
        return false;
    }

    auto& cfg = tools3000::core::ConfigManager::instance();
    const bool dark = tools3000::core::NativeThemePalette::isEffectiveDarkMode();
    const std::string accentId = cfg.get<std::string>("/general/accentColor", "blue");
    const std::string lang = cfg.get<std::string>("/general/language", "zh-CN");

    const HMONITOR mon = tools3000::core::dpi::activeMonitor();
    const RECT work = tools3000::core::dpi::workArea(mon);
    const unsigned dpi = tools3000::core::dpi::effectiveDpiForMonitor(mon);
    const float scale = tools3000::core::dpi::scaleForDpi(dpi);
    const int w = tools3000::core::dpi::scaleMetric(680, scale);
    const int h = tools3000::core::dpi::scaleMetric(500, scale);
    const int x = work.left + (work.right - work.left - w) / 2;
    const int y = work.top + (work.bottom - work.top - h) / 2;

    json showPayload = {
        {"targetPath", tools3000::core::WinUtils::wstringToUtf8(targetPath)},
        {"x", x},
        {"y", y},
        {"width", w},
        {"height", h},
    };
    json apPayload = {
        {"dark", dark},
        {"accentId", accentId},
        {"accentHex", accentIdToHex(accentId)},
        {"language", lang},
    };

    const std::string appDirUtf8 = tools3000::core::WinUtils::wstringToUtf8(
        tools3000::core::WinUtils::getExeDirectory().wstring());
    const std::string showStr = showPayload.dump();
    const std::string apStr = apPayload.dump();

    outExitCode = api.locksmithRunBlocking(appDirUtf8.c_str(), showStr.c_str(), apStr.c_str());
    api.unload();
    return true;
}

// ── FFI 回调分发（Rust Slint 线程 -> C++ 主线程 / 异步桥） ───────────────────

void NativeUiHost::onNativeActionStatic(void* userData, const char* actionJsonUtf8) {
    if (!userData || !actionJsonUtf8) return;
    auto* self = static_cast<NativeUiHost*>(userData);
    std::string raw(actionJsonUtf8);
    tools3000::core::MainThreadDispatcher::instance().post([self, raw = std::move(raw)]() {
        self->handleNativeAction(raw);
    });
}

void NativeUiHost::handleNativeAction(const std::string& actionJson) {
    json obj = json::parse(actionJson, nullptr, false);
    if (!obj.is_object()) return;
    const std::string target = obj.value("target", "");
    const std::string type = obj.value("type", "");
    if (target == "search") {
        handleSearchAction(type, actionJson);
    } else if (target == "tray") {
        handleTrayAction(type, actionJson);
    } else if (target == "translate") {
        TranslateActionHandler cb;
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            cb = m_translateActionHandler;
        }
        if (cb) {
            std::string arg = obj.value("code", "");
            if (arg.empty() && obj.contains("pinned") && obj["pinned"].is_boolean()) {
                arg = obj["pinned"].get<bool>() ? "1" : "0";
            }
            cb(type, arg);
        }
    }
}

void NativeUiHost::handleSearchAction(const std::string& type, const std::string& rawJson) {
    json obj = json::parse(rawJson, nullptr, false);
    auto& bridge = tools3000::core::MessageBridge::instance();

    if (type == "queryChanged") {
        m_currentQuery = obj.value("query", "");
        executeSearchQueryAsync(m_currentQuery, m_currentCategory, m_currentFolderScope);
    } else if (type == "categoryChanged") {
        m_currentCategory = obj.value("category", "all");
        executeSearchQueryAsync(m_currentQuery, m_currentCategory, m_currentFolderScope);
    } else if (type == "clearFolderScope") {
        m_currentFolderScope.clear();
        executeSearchQueryAsync(m_currentQuery, m_currentCategory, m_currentFolderScope);
    } else if (type == "sortChanged") {
        m_currentSortField = obj.value("field", "relevance");
        m_currentSortDesc = obj.value("desc", false);
        executeSearchQueryAsync(m_currentQuery, m_currentCategory, m_currentFolderScope);
    } else if (type == "openItem") {
        json req = {
            {"id", 0},
            {"method", "search.openFile"},
            {"params", {{"path", obj.value("path", "")}, {"resultType", obj.value("resultType", "")}}},
        };
        bridge.handleMessageAsync(req.dump(), [](const std::string&) {});
    } else if (type == "openFolder") {
        json req = {{"id", 0}, {"method", "search.openFolder"}, {"params", {{"path", obj.value("path", "")}}}};
        bridge.handleMessageAsync(req.dump(), [](const std::string&) {});
    } else if (type == "openAsAdmin") {
        json req = {
            {"id", 0},
            {"method", "search.openFileAsAdmin"},
            {"params", {{"path", obj.value("path", "")}, {"resultType", obj.value("resultType", "")}}},
        };
        bridge.handleMessageAsync(req.dump(), [](const std::string&) {});
    } else if (type == "copyPath") {
        const std::string path = obj.value("path", "");
        json req = {{"id", 0}, {"method", "system.copyText"}, {"params", {{"text", path}}}};
        bridge.handleMessageAsync(req.dump(), [this](const std::string& respRaw) {
            if (!m_initialized.load(std::memory_order_acquire) || !m_api.searchShowToast) return;
            const json parsed = json::parse(respRaw, nullptr, false);
            const json& result = (parsed.is_object() && parsed.contains("result")) ? parsed["result"] : parsed;
            if (result.is_object() && result.value("success", false)) {
                m_api.searchShowToast("Copied");
            }
        });
    } else if (type == "copyFile") {
        json req = {{"id", 0}, {"method", "search.copyFile"}, {"params", {{"path", obj.value("path", "")}}}};
        bridge.handleMessageAsync(req.dump(), [this](const std::string&) {
            if (m_api.searchShowToast) m_api.searchShowToast("Copied");
        });
    } else if (type == "copyText") {
        if (tools3000::core::WinUtils::copyToClipboard(obj.value("text", ""))) {
            if (m_api.searchShowToast) m_api.searchShowToast("Copied");
        }
    } else if (type == "quickLook") {
        json req = {{"id", 0}, {"method", "search.quickLook"}, {"params", {{"path", obj.value("path", "")}}}};
        bridge.handleMessageAsync(req.dump(), [](const std::string&) {});
    } else if (type == "deleteItem") {
        json req = {{"id", 0}, {"method", "search.deleteFile"}, {"params", {{"path", obj.value("path", "")}}}};
        bridge.handleMessageAsync(req.dump(), [this](const std::string& respRaw) {
            const json parsed = json::parse(respRaw, nullptr, false);
            const json& result = (parsed.is_object() && parsed.contains("result")) ? parsed["result"] : parsed;
            if (result.is_object() && result.value("success", false)) {
                executeSearchQueryAsync(m_currentQuery, m_currentCategory, m_currentFolderScope);
            }
        });
    } else if (type == "rebuildIndex") {
        json req = {{"id", 0}, {"method", "search.rebuildIndex"}, {"params", json::object()}};
        bridge.handleMessageAsync(req.dump(), [](const std::string&) {});
    } else if (type == "clearHistory") {
        json req = {{"id", 0}, {"method", "search.clearSearchHistory"}, {"params", json::object()}};
        bridge.handleMessageAsync(req.dump(), [this](const std::string&) {
            refreshSearchHistoryAsync();
        });
    } else if (type == "pinChanged") {
        tools3000::core::ConfigManager::instance().set("/search/windowPinned", obj.value("pinned", false));
    } else if (type == "maximizedChanged") {
        tools3000::core::ConfigManager::instance().set("/search/windowMaximized", obj.value("maximized", false));
    } else if (type == "boundsCommitted") {
        const int w = obj.value("width", 0);
        const int h = obj.value("height", 0);
        if (w > 200 && h > 200) {
            HWND hwnd = getSearchHwnd();
            const float scale = hwnd ? (static_cast<float>(GetDpiForWindow(hwnd)) / 96.0f) : 1.0f;
            auto& cfg = tools3000::core::ConfigManager::instance();
            cfg.set("/search/windowWidth", static_cast<int>(std::lround(w / std::max(0.5f, scale))));
            cfg.set("/search/windowHeight", static_cast<int>(std::lround(h / std::max(0.5f, scale))));
        }
    } else if (type == "focusChanged") {
        const bool focused = obj.value("focused", true);
        const uint64_t nowTick = GetTickCount64();
        const uint64_t lastShow = m_lastSearchShowTick.load(std::memory_order_acquire);
        const bool withinGrace = (lastShow > 0 && nowTick >= lastShow && (nowTick - lastShow) < 350);
        if (!focused && !withinGrace && !isSearchPinned() &&
            tools3000::core::ConfigManager::instance().get<bool>("/search/hideOnBlur", false)) {
            hideSearch();
        }
    } else if (type == "hidden") {
        tools3000::core::MessageBridge::instance().handleMessage(
            R"({"id":0,"method":"search.windowHidden","params":{}})");
    }
}

void NativeUiHost::handleTrayAction(const std::string& type, const std::string& rawJson) {
    json obj = json::parse(rawJson, nullptr, false);
    auto& bridge = tools3000::core::MessageBridge::instance();

    if (type == "toggleModule") {
        const std::string id = obj.value("id", "");
        const std::string pluginId = obj.value("pluginId", id);
        if (id == "remote_boost") {
            const bool next = !tools3000::core::ConfigManager::instance().get<bool>("/remote/enabled", true);
            json req = {{"id", 0}, {"method", "remote.updateSettings"}, {"params", {{"enabled", next}}}};
            bridge.handleMessageAsync(req.dump(), [this](const std::string&) { refreshTrayState(); });
        } else {
            json listRes = bridge.invokeHandler("plugins.getAll", json::object());
            bool currentlyEnabled = false;
            const json* arr = listRes.is_array()
                ? &listRes
                : (listRes.is_object() && listRes.contains("plugins") && listRes["plugins"].is_array()
                    ? &listRes["plugins"]
                    : nullptr);
            if (arr) {
                for (const auto& p : *arr) {
                    if (p.is_object() && p.value("id", "") == pluginId) {
                        currentlyEnabled = p.value("active", false) || p.value("enabled", false);
                        break;
                    }
                }
            }
            json req = {
                {"id", 0},
                {"method", "plugins.setEnabled"},
                {"params", {{"id", pluginId}, {"enabled", !currentlyEnabled}}},
            };
            bridge.handleMessageAsync(req.dump(), [this](const std::string&) { refreshTrayState(); });
        }
    } else if (type == "action") {
        json req = {{"id", 0}, {"method", "tray.action"}, {"params", {{"action", obj.value("action", "")}}}};
        bridge.handleMessageAsync(req.dump(), [](const std::string&) {});
    } else if (type == "pinPaste") {
        json req = {{"id", 0}, {"method", "capture.pasteAsPin"}, {"params", json::object()}};
        bridge.handleMessageAsync(req.dump(), [](const std::string&) {});
    } else if (type == "pinToggleAllVisibility") {
        json req = {{"id", 0}, {"method", "capture.pinGroupControl"}, {"params", {{"action", "toggleAllVisibility"}}}};
        bridge.handleMessageAsync(req.dump(), [this](const std::string&) { refreshTrayState(); });
    } else if (type == "pinCloseAll") {
        json req = {{"id", 0}, {"method", "capture.pinGroupControl"}, {"params", {{"action", "closeAll"}}}};
        bridge.handleMessageAsync(req.dump(), [this](const std::string&) { refreshTrayState(); });
    } else if (type == "toggleElevated") {
        const std::string act = isProcessElevated() ? "restartDemoted" : "restartElevated";
        json req = {{"id", 0}, {"method", "tray.action"}, {"params", {{"action", act}}}};
        bridge.handleMessageAsync(req.dump(), [](const std::string&) {});
    } else if (type == "updateTrigger") {
        json upd = bridge.invokeHandler("app.getUpdateState", json::object());
        const bool ready = upd.is_object() && upd.value("readyToInstall", false);
        json req = {{"id", 0}, {"method", ready ? "app.installUpdate" : "app.downloadUpdate"}, {"params", json::object()}};
        bridge.handleMessageAsync(req.dump(), [this](const std::string&) { refreshTrayState(); });
    } else if (type == "restartNow") {
        json req = {{"id", 0}, {"method", "app.restart"}, {"params", json::object()}};
        bridge.handleMessageAsync(req.dump(), [](const std::string&) {});
    }
}

}  // namespace tools3000::ui
