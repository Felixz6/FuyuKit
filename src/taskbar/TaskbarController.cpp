#include "taskbar/TaskbarController.h"

#include "core/logger/Logger.h"
#include "core/utils/WinUtils.h"

#include <dwmapi.h>
#include <objbase.h>
#include <tlhelp32.h>
#include <powrprof.h>

#include <algorithm>
#include <cmath>
#include <cwctype>
#include <filesystem>
#include <format>
#include <unordered_map>
#include <unordered_set>

#include "tap_constants.hpp"

namespace tools3000::taskbar {

namespace {

enum ACCENT_STATE : INT {
    ACCENT_DISABLED = 0,
    ACCENT_ENABLE_GRADIENT = 1,
    ACCENT_ENABLE_TRANSPARENTGRADIENT = 2,
    ACCENT_ENABLE_BLURBEHIND = 3,
    ACCENT_ENABLE_ACRYLICBLURBEHIND = 4,
};

struct ACCENT_POLICY {
    ACCENT_STATE AccentState;
    UINT AccentFlags;
    COLORREF GradientColor;
    LONG AnimationId;
};

enum WINDOWCOMPOSITIONATTRIB : INT {
    WCA_ACCENT_POLICY = 0x13,
};

struct WINDOWCOMPOSITIONATTRIBDATA {
    WINDOWCOMPOSITIONATTRIB Attrib;
    LPVOID pvData;
    UINT cbData;
};

using PfnSetWindowCompositionAttribute = BOOL(WINAPI*)(HWND, const WINDOWCOMPOSITIONATTRIBDATA*);
using PfnRtlGetVersion = LONG(WINAPI*)(PRTL_OSVERSIONINFOW);
using PfnEnsureTaskbarTapInjected = HRESULT(*)(HWND, DWORD*);

constexpr UINT kMsgRefresh = WM_APP + 1;
constexpr UINT kMsgApplyConfig = WM_APP + 2;
constexpr UINT kMsgRestore = WM_APP + 3;
constexpr UINT kMsgReattach = WM_APP + 4;
constexpr UINT kMsgStop = WM_APP + 5;
constexpr UINT_PTR kTimerDebounceId = 1;
constexpr UINT kDebounceMs = 45;

constexpr wchar_t kWorkerClassName[] = L"FuyuKit_TaskbarWorkerWnd";

struct AppliedState {
    TaskbarMode mode = TaskbarMode::Normal;
    std::uint32_t abgr = 0;
    float blurRadius = 0.0f;
    bool showLine = true;

    bool matches(const ResolvedTaskbarAppearance& other) const noexcept {
        return mode == other.mode &&
               abgr == other.abgr &&
               std::fabs(blurRadius - other.blurRadius) < 0.01f &&
               showLine == other.showLine;
    }
};

struct TaskbarWindowEntry {
    HWND hwnd = nullptr;
    HMONITOR monitor = nullptr;
};

struct WorkerState {
    std::uint32_t osBuild = 0;
    bool isWin11 = false;
    UINT wmTaskbarCreated = 0;

    HMODULE tapModule = nullptr;
    PfnEnsureTaskbarTapInjected ensureInjected = nullptr;
    HANDLE pipeHandle = INVALID_HANDLE_VALUE;
    DWORD attachedExplorerPid = 0;
    bool autoAttachAttempted = false;

    PfnSetWindowCompositionAttribute setWca = nullptr;
    std::unordered_set<HWND> restoredWin10Taskbars;
    std::unordered_map<HWND, AppliedState> lastApplied;

    bool energySaverActive = false;
    bool forceRestoreOnly = false;

    HPOWERNOTIFY powerNotify = nullptr;
    std::vector<HWINEVENTHOOK> hooks;
    std::vector<TaskbarWindowEntry> taskbars;
};

std::wstring toLowerWide(std::wstring_view text) {
    std::wstring out;
    out.reserve(text.size());
    for (const wchar_t ch : text) {
        out.push_back(static_cast<wchar_t>(std::towlower(ch)));
    }
    return out;
}

std::wstring getWindowClassName(HWND hwnd) {
    wchar_t buf[128]{};
    const int len = GetClassNameW(hwnd, buf, static_cast<int>(std::size(buf)));
    return len > 0 ? std::wstring(buf, static_cast<std::size_t>(len)) : std::wstring();
}

std::wstring getWindowProcessBaseName(HWND hwnd) {
    DWORD pid = 0;
    GetWindowThreadProcessId(hwnd, &pid);
    if (!pid) return {};

    HANDLE proc = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!proc) return {};

    wchar_t pathBuf[MAX_PATH]{};
    DWORD len = static_cast<DWORD>(std::size(pathBuf));
    std::wstring result;
    if (QueryFullProcessImageNameW(proc, 0, pathBuf, &len) && len > 0) {
        result = toLowerWide(std::filesystem::path(pathBuf, pathBuf + len).filename().wstring());
    }
    CloseHandle(proc);
    return result;
}

bool isWindowCloaked(HWND hwnd) noexcept {
    DWORD cloaked = 0;
    if (SUCCEEDED(DwmGetWindowAttribute(hwnd, DWMWA_CLOAKED, &cloaked, sizeof(cloaked)))) {
        return cloaked != 0;
    }
    return false;
}

std::vector<TaskbarWindowEntry> enumerateTaskbars() {
    std::vector<TaskbarWindowEntry> result;
    if (HWND primary = FindWindowW(L"Shell_TrayWnd", nullptr)) {
        result.push_back({primary, MonitorFromWindow(primary, MONITOR_DEFAULTTONEAREST)});
    }
    HWND secondary = nullptr;
    while ((secondary = FindWindowExW(nullptr, secondary, L"Shell_SecondaryTrayWnd", nullptr)) != nullptr) {
        result.push_back({secondary, MonitorFromWindow(secondary, MONITOR_DEFAULTTONEAREST)});
    }
    return result;
}

std::filesystem::path getCurrentPluginDirectory() {
    HMODULE selfMod = nullptr;
    if (GetModuleHandleExW(
            GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
            reinterpret_cast<LPCWSTR>(&getCurrentPluginDirectory),
            &selfMod)) {
        wchar_t pathBuf[MAX_PATH * 2]{};
        const DWORD len = GetModuleFileNameW(selfMod, pathBuf, static_cast<DWORD>(std::size(pathBuf)));
        if (len > 0) {
            return std::filesystem::path(pathBuf, pathBuf + len).parent_path();
        }
    }
    return {};
}

std::string formatHresultMessage(HRESULT hr) {
    wchar_t* msgBuf = nullptr;
    const DWORD flags = FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS;
    const DWORD len = FormatMessageW(flags, nullptr, static_cast<DWORD>(hr), MAKELANGID(LANG_NEUTRAL, SUBLANG_DEFAULT),
        reinterpret_cast<LPWSTR>(&msgBuf), 0, nullptr);
    std::string text;
    if (len > 0 && msgBuf) {
        std::wstring ws(msgBuf, len);
        while (!ws.empty() && (ws.back() == L'\r' || ws.back() == L'\n' || ws.back() == L' ')) {
            ws.pop_back();
        }
        text = tools3000::core::WinUtils::wstringToUtf8(ws);
    }
    if (msgBuf) LocalFree(msgBuf);
    if (text.empty()) {
        text = std::format("HRESULT 0x{:08X}", static_cast<std::uint32_t>(hr));
    }
    return text;
}

bool hasHardConflict(const std::vector<std::string>& conflicts) {
    for (const auto& name : conflicts) {
        if (name == "TranslucentTB" || name == "ExplorerTAP.dll") {
            return true;
        }
    }
    return false;
}

HRESULT sendPipeCommand(WorkerState& ws, const TapPipeRequest& req, std::uint32_t* outValue = nullptr) noexcept {
    if (ws.pipeHandle == INVALID_HANDLE_VALUE) {
        return HRESULT_FROM_WIN32(ERROR_PIPE_NOT_CONNECTED);
    }

    DWORD written = 0;
    if (!WriteFile(ws.pipeHandle, &req, sizeof(req), &written, nullptr) || written != sizeof(req)) {
        return HRESULT_FROM_WIN32(GetLastError());
    }

    TapPipeResponse resp{};
    DWORD read = 0;
    if (!ReadFile(ws.pipeHandle, &resp, sizeof(resp), &read, nullptr) || read != sizeof(resp)) {
        return HRESULT_FROM_WIN32(GetLastError());
    }

    if (outValue) {
        *outValue = resp.value;
    }
    return static_cast<HRESULT>(resp.hr);
}

HANDLE openTapPipeWithRetry(DWORD explorerPid, HRESULT* outHr) noexcept {
    wchar_t pipeName[96]{};
    FormatTapEventName(pipeName, TAP_PIPE_NAME_FMT, explorerPid);

    DWORD lastErr = ERROR_FILE_NOT_FOUND;
    for (int attempt = 0; attempt < 25; ++attempt) {
        HANDLE h = CreateFileW(
            pipeName,
            GENERIC_READ | GENERIC_WRITE,
            0,
            nullptr,
            OPEN_EXISTING,
            0,
            nullptr);
        if (h != INVALID_HANDLE_VALUE) {
            DWORD mode = PIPE_READMODE_MESSAGE;
            SetNamedPipeHandleState(h, &mode, nullptr, nullptr);
            if (outHr) *outHr = S_OK;
            return h;
        }
        lastErr = GetLastError();
        if (lastErr == ERROR_PIPE_BUSY) {
            WaitNamedPipeW(pipeName, 500);
        } else if (lastErr == ERROR_FILE_NOT_FOUND) {
            Sleep(150);
        } else {
            break;
        }
    }
    if (outHr) *outHr = HRESULT_FROM_WIN32(lastErr);
    return INVALID_HANDLE_VALUE;
}

struct EnumWindowsContext {
    std::unordered_map<HMONITOR, TaskbarMonitorState> states;
    std::unordered_set<HWND> taskbarSet;
    HWND foregroundHwnd = nullptr;
    DWORD selfPid = 0;
};

BOOL CALLBACK enumWindowsCallback(HWND hwnd, LPARAM lParam) {
    auto* ctx = reinterpret_cast<EnumWindowsContext*>(lParam);
    if (!IsWindowVisible(hwnd) || ctx->taskbarSet.contains(hwnd)) {
        return TRUE;
    }

    if (isWindowCloaked(hwnd)) {
        return TRUE;
    }

    const LONG_PTR exStyle = GetWindowLongPtrW(hwnd, GWL_EXSTYLE);
    const std::wstring className = getWindowClassName(hwnd);
    if (className == L"Progman" || className == L"WorkerW" || className == L"Shell_TrayWnd" || className == L"Shell_SecondaryTrayWnd") {
        return TRUE;
    }

    const bool isTaskViewClass = (className == L"MultitaskingViewFrame" || className == L"XamlExplorerHostIslandWindow");
    if (isTaskViewClass) {
        RECT rect{};
        if (GetWindowRect(hwnd, &rect) && (rect.right - rect.left) > 100 && (rect.bottom - rect.top) > 100) {
            for (auto& [mon, st] : ctx->states) {
                st.taskViewOpen = true;
            }
        }
        return TRUE;
    }

    const std::wstring procName = getWindowProcessBaseName(hwnd);
    if (procName == L"startmenuexperiencehost.exe" ||
        procName == L"searchhost.exe" ||
        procName == L"searchapp.exe" ||
        procName == L"searchui.exe") {
        const HMONITOR mon = MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST);
        if (auto it = ctx->states.find(mon); it != ctx->states.end()) {
            it->second.startOrSearchOpen = true;
        }
        return TRUE;
    }

    if (IsIconic(hwnd)) {
        return TRUE;
    }

    if ((exStyle & WS_EX_TOOLWINDOW) != 0 || (exStyle & WS_EX_NOACTIVATE) != 0) {
        return TRUE;
    }

    RECT rect{};
    if (!GetWindowRect(hwnd, &rect) || (rect.right - rect.left) <= 1 || (rect.bottom - rect.top) <= 1) {
        return TRUE;
    }

    DWORD pid = 0;
    GetWindowThreadProcessId(hwnd, &pid);
    if (pid == ctx->selfPid && className == kWorkerClassName) {
        return TRUE;
    }

    const HMONITOR mon = MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST);
    auto it = ctx->states.find(mon);
    if (it == ctx->states.end()) {
        return TRUE;
    }

    it->second.hasVisibleWindow = true;
    if (IsZoomed(hwnd)) {
        it->second.hasMaximizedWindow = true;
    }
    return TRUE;
}

bool queryInitialPowerSaver() noexcept {
    SYSTEM_POWER_STATUS sps{};
    if (GetSystemPowerStatus(&sps)) {
        return sps.SystemStatusFlag == 1;
    }
    return false;
}

WorkerState& threadWorkerState() {
    static thread_local WorkerState s_state;
    return s_state;
}

} // namespace

TaskbarController& TaskbarController::instance() {
    static TaskbarController inst;
    return inst;
}

TaskbarController::~TaskbarController() {
    stop();
}

std::uint32_t TaskbarController::queryWindowsBuildNumber() noexcept {
    HMODULE ntdll = GetModuleHandleW(L"ntdll.dll");
    if (!ntdll) return 0;
    const auto fn = reinterpret_cast<PfnRtlGetVersion>(GetProcAddress(ntdll, "RtlGetVersion"));
    if (!fn) return 0;

    RTL_OSVERSIONINFOW info{};
    info.dwOSVersionInfoSize = sizeof(info);
    if (fn(&info) == 0) {
        return info.dwBuildNumber;
    }
    return 0;
}

std::vector<std::string> TaskbarController::detectConflicts() {
    std::vector<std::string> found;
    auto addUnique = [&found](const std::string& label) {
        if (std::find(found.begin(), found.end(), label) == found.end()) {
            found.push_back(label);
        }
    };

    HANDLE procSnap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (procSnap != INVALID_HANDLE_VALUE) {
        PROCESSENTRY32W entry{};
        entry.dwSize = sizeof(entry);
        if (Process32FirstW(procSnap, &entry)) {
            do {
                const std::wstring exe = toLowerWide(entry.szExeFile);
                if (exe == L"translucenttb.exe") {
                    addUnique("TranslucentTB");
                } else if (exe == L"windhawk.exe") {
                    addUnique("Windhawk");
                } else if (exe == L"explorerpatcher.exe" || exe == L"ep_setup.exe") {
                    addUnique("ExplorerPatcher");
                }
            } while (Process32NextW(procSnap, &entry));
        }
        CloseHandle(procSnap);
    }

    HWND primaryTaskbar = FindWindowW(L"Shell_TrayWnd", nullptr);
    DWORD explorerPid = 0;
    if (primaryTaskbar) {
        GetWindowThreadProcessId(primaryTaskbar, &explorerPid);
    }
    if (explorerPid) {
        HANDLE modSnap = CreateToolhelp32Snapshot(TH32CS_SNAPMODULE | TH32CS_SNAPMODULE32, explorerPid);
        if (modSnap != INVALID_HANDLE_VALUE) {
            MODULEENTRY32W mod{};
            mod.dwSize = sizeof(mod);
            if (Module32FirstW(modSnap, &mod)) {
                do {
                    const std::wstring name = toLowerWide(mod.szModule);
                    if (name == L"explorertap.dll") {
                        addUnique("ExplorerTAP.dll");
                    } else if (name.find(L"startallback") != std::wstring::npos) {
                        addUnique("StartAllBack");
                    } else if (name.find(L"ep_taskbar") != std::wstring::npos) {
                        addUnique("ExplorerPatcher");
                    } else if (name.find(L"windhawk") != std::wstring::npos) {
                        addUnique("Windhawk");
                    }
                } while (Module32NextW(modSnap, &mod));
            }
            CloseHandle(modSnap);
        }
    }

    return found;
}

bool TaskbarController::start(const TaskbarConfig& initialConfig) {
    if (m_running.load()) {
        updateConfig(initialConfig);
        return true;
    }

    const std::uint32_t osBuild = queryWindowsBuildNumber();
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_config = initialConfig;
        m_status.running = true;
        m_status.osBuild = osBuild;
        m_status.isWindows11 = osBuild >= 22000;
        m_status.attached = false;
        m_status.backend = m_status.isWindows11 ? "win11_tap" : "win10_swca";
        m_status.conflicts = detectConflicts();
        m_status.lastErrorHr = 0;
        m_status.lastError.clear();
        m_status.config = initialConfig;
    }

    s_activeInstance.store(this);
    m_running.store(true);
    m_refreshQueued.store(false);

    HANDLE readyEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    m_workerThread = std::thread([this, osBuild, readyEvent]() {
        m_workerThreadId.store(GetCurrentThreadId());
        if (readyEvent) SetEvent(readyEvent);
        workerThreadMain(osBuild);
    });

    if (readyEvent) {
        WaitForSingleObject(readyEvent, 2000);
        CloseHandle(readyEvent);
    }

    LOG_INFO("Taskbar beautifier controller started (build={}, mode={})",
        osBuild, osBuild >= 22000 ? "win11_tap" : "win10_swca");
    return true;
}

void TaskbarController::stop() {
    if (!m_running.exchange(false)) {
        return;
    }

    const HWND hwnd = m_workerHwnd.load();
    if (hwnd) {
        PostMessageW(hwnd, kMsgStop, 0, 0);
    } else if (const DWORD tid = m_workerThreadId.load(); tid != 0) {
        PostThreadMessageW(tid, WM_QUIT, 0, 0);
    }

    if (m_workerThread.joinable()) {
        m_workerThread.join();
    }

    m_workerHwnd.store(nullptr);
    m_workerThreadId.store(0);
    m_refreshQueued.store(false);
    s_activeInstance.store(nullptr);

    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_status.running = false;
        m_status.attached = false;
        m_status.backend = "none";
        m_status.monitorCount = 0;
    }

    LOG_INFO("Taskbar beautifier controller stopped and taskbars restored");
}

void TaskbarController::updateConfig(const TaskbarConfig& newConfig) {
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_config = newConfig;
        m_status.config = newConfig;
    }
    if (HWND hwnd = m_workerHwnd.load()) {
        PostMessageW(hwnd, kMsgApplyConfig, 0, 0);
    }
}

void TaskbarController::restoreDefault() {
    if (HWND hwnd = m_workerHwnd.load()) {
        PostMessageW(hwnd, kMsgRestore, 0, 0);
    }
}

void TaskbarController::requestReattach() {
    if (HWND hwnd = m_workerHwnd.load()) {
        PostMessageW(hwnd, kMsgReattach, 0, 0);
    }
}

TaskbarStatusSnapshot TaskbarController::getSnapshot() const {
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_status;
}

void TaskbarController::setStateChangedCallback(StateChangedCallback cb) {
    std::lock_guard<std::mutex> lock(m_mutex);
    m_stateChangedCb = std::move(cb);
}

void TaskbarController::notifyStateChanged(const TaskbarStatusSnapshot& snap) const {
    StateChangedCallback cb;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        cb = m_stateChangedCb;
    }
    if (cb) {
        cb(snap);
    }
}

void TaskbarController::postRefresh() {
    HWND hwnd = m_workerHwnd.load();
    if (!hwnd) return;
    if (!m_refreshQueued.exchange(true)) {
        PostMessageW(hwnd, kMsgRefresh, 0, 0);
    }
}

void CALLBACK TaskbarController::winEventProc(
    HWINEVENTHOOK,
    DWORD event,
    HWND hwnd,
    LONG idObject,
    LONG idChild,
    DWORD,
    DWORD) {
    auto* self = s_activeInstance.load();
    if (!self || !self->m_running.load()) return;

    if (event == EVENT_SYSTEM_FOREGROUND ||
        event == EVENT_SYSTEM_MOVESIZEEND ||
        event == EVENT_SYSTEM_MINIMIZESTART ||
        event == EVENT_SYSTEM_MINIMIZEEND ||
        (idObject == OBJID_WINDOW && idChild == CHILDID_SELF && hwnd != nullptr)) {
        self->postRefresh();
    }
}

LRESULT CALLBACK TaskbarController::workerWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    auto* self = s_activeInstance.load();
    auto& ws = threadWorkerState();

    if (ws.wmTaskbarCreated != 0 && msg == ws.wmTaskbarCreated) {
        if (self) {
            LOG_INFO("TaskbarCreated received; re-attaching after explorer restart");
            self->detachTapInterface();
            ws.autoAttachAttempted = false;
            ws.lastApplied.clear();
            ws.restoredWin10Taskbars.clear();
            ws.forceRestoreOnly = false;
            self->attachIfNeeded();
            self->recomputeAndApply(true);
            self->notifyStateChanged(self->getSnapshot());
        }
        return 0;
    }

    if (self) {
        switch (msg) {
        case kMsgRefresh:
            self->m_refreshQueued.store(false);
            SetTimer(hwnd, kTimerDebounceId, kDebounceMs, nullptr);
            return 0;
        case WM_TIMER:
            if (wParam == kTimerDebounceId) {
                KillTimer(hwnd, kTimerDebounceId);
                if (!ws.forceRestoreOnly) {
                    self->recomputeAndApply(false);
                }
            }
            return 0;
        case kMsgApplyConfig:
            ws.forceRestoreOnly = false;
            self->attachIfNeeded();
            self->recomputeAndApply(true);
            return 0;
        case kMsgRestore:
            ws.forceRestoreOnly = true;
            self->restoreAllTaskbars();
            return 0;
        case kMsgReattach:
            ws.forceRestoreOnly = false;
            self->detachTapInterface();
            ws.autoAttachAttempted = false;
            ws.lastApplied.clear();
            self->attachIfNeeded();
            self->recomputeAndApply(true);
            self->notifyStateChanged(self->getSnapshot());
            return 0;
        case kMsgStop:
            KillTimer(hwnd, kTimerDebounceId);
            self->restoreAllTaskbars();
            DestroyWindow(hwnd);
            return 0;
        case WM_DISPLAYCHANGE:
            ws.lastApplied.clear();
            self->recomputeAndApply(true);
            return 0;
        case WM_POWERBROADCAST:
            if (wParam == PBT_POWERSETTINGCHANGE && lParam != 0) {
                const auto* setting = reinterpret_cast<const POWERBROADCAST_SETTING*>(lParam);
                if (IsEqualGUID(setting->PowerSetting, GUID_POWER_SAVING_STATUS) && setting->DataLength >= sizeof(DWORD)) {
                    const DWORD flag = *reinterpret_cast<const DWORD*>(setting->Data);
                    ws.energySaverActive = (flag != 0);
                    self->postRefresh();
                }
            }
            return TRUE;
        case WM_DESTROY:
            PostQuitMessage(0);
            return 0;
        default:
            break;
        }
    }

    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

void TaskbarController::workerThreadMain(std::uint32_t osBuild) {
    auto& ws = threadWorkerState();
    ws = WorkerState{};
    ws.osBuild = osBuild;
    ws.isWin11 = osBuild >= 22000;
    ws.wmTaskbarCreated = RegisterWindowMessageW(L"TaskbarCreated");
    ws.energySaverActive = queryInitialPowerSaver();

    if (!ws.isWin11) {
        if (HMODULE user32 = GetModuleHandleW(L"user32.dll")) {
            ws.setWca = reinterpret_cast<PfnSetWindowCompositionAttribute>(
                GetProcAddress(user32, "SetWindowCompositionAttribute"));
        }
    }

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = &TaskbarController::workerWndProc;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.lpszClassName = kWorkerClassName;
    RegisterClassExW(&wc);

    HWND hwnd = CreateWindowExW(
        WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE,
        kWorkerClassName,
        L"",
        WS_POPUP,
        0, 0, 0, 0,
        nullptr, nullptr, wc.hInstance, nullptr);
    m_workerHwnd.store(hwnd);

    if (hwnd) {
        ws.powerNotify = RegisterPowerSettingNotification(hwnd, &GUID_POWER_SAVING_STATUS, DEVICE_NOTIFY_WINDOW_HANDLE);

        const DWORD hookFlags = WINEVENT_OUTOFCONTEXT | WINEVENT_SKIPOWNPROCESS;
        const std::pair<DWORD, DWORD> ranges[] = {
            {EVENT_SYSTEM_FOREGROUND, EVENT_SYSTEM_FOREGROUND},
            {EVENT_SYSTEM_MOVESIZEEND, EVENT_SYSTEM_MOVESIZEEND},
            {EVENT_SYSTEM_MINIMIZESTART, EVENT_SYSTEM_MINIMIZEEND},
            {EVENT_OBJECT_SHOW, EVENT_OBJECT_HIDE},
            {EVENT_OBJECT_DESTROY, EVENT_OBJECT_DESTROY},
            {EVENT_OBJECT_STATECHANGE, EVENT_OBJECT_STATECHANGE},
            {EVENT_OBJECT_CLOAKED, EVENT_OBJECT_UNCLOAKED},
        };
        for (const auto& [minEv, maxEv] : ranges) {
            if (HWINEVENTHOOK h = SetWinEventHook(minEv, maxEv, nullptr, &TaskbarController::winEventProc, 0, 0, hookFlags)) {
                ws.hooks.push_back(h);
            }
        }

        attachIfNeeded();
        recomputeAndApply(true);

        MSG msg{};
        while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }

        for (HWINEVENTHOOK h : ws.hooks) {
            UnhookWinEvent(h);
        }
        ws.hooks.clear();

        if (ws.powerNotify) {
            UnregisterPowerSettingNotification(ws.powerNotify);
            ws.powerNotify = nullptr;
        }
    }

    restoreAllTaskbars();
    detachTapInterface();
    if (ws.tapModule) {
        FreeLibrary(ws.tapModule);
        ws.tapModule = nullptr;
        ws.ensureInjected = nullptr;
    }

    UnregisterClassW(kWorkerClassName, wc.hInstance);
    m_workerHwnd.store(nullptr);
}

void TaskbarController::detachTapInterface() noexcept {
    auto& ws = threadWorkerState();
    if (ws.pipeHandle != INVALID_HANDLE_VALUE) {
        CloseHandle(ws.pipeHandle);
        ws.pipeHandle = INVALID_HANDLE_VALUE;
    }
    ws.attachedExplorerPid = 0;
}

void TaskbarController::attachIfNeeded() {
    auto& ws = threadWorkerState();
    ws.taskbars = enumerateTaskbars();
    const auto conflicts = detectConflicts();

    if (!ws.isWin11) {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_status.conflicts = conflicts;
        m_status.monitorCount = ws.taskbars.size();
        m_status.attached = ws.setWca != nullptr;
        m_status.backend = "win10_swca";
        if (!ws.setWca) {
            m_status.lastErrorHr = E_NOTIMPL;
            m_status.lastError = "SetWindowCompositionAttribute unavailable";
        } else {
            m_status.lastErrorHr = 0;
            m_status.lastError.clear();
        }
        return;
    }

    HWND primary = FindWindowW(L"Shell_TrayWnd", nullptr);
    DWORD explorerPid = 0;
    if (primary) {
        GetWindowThreadProcessId(primary, &explorerPid);
    }

    if (ws.pipeHandle != INVALID_HANDLE_VALUE && explorerPid != 0 && explorerPid == ws.attachedExplorerPid) {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_status.conflicts = conflicts;
        m_status.monitorCount = ws.taskbars.size();
        m_status.attached = true;
        return;
    }

    if (ws.pipeHandle != INVALID_HANDLE_VALUE && explorerPid != ws.attachedExplorerPid) {
        detachTapInterface();
        ws.autoAttachAttempted = false;
        ws.lastApplied.clear();
    }

    if (ws.autoAttachAttempted) {
        return;
    }
    ws.autoAttachAttempted = true;

    if (!primary || !explorerPid) {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_status.conflicts = conflicts;
        m_status.attached = false;
        m_status.lastErrorHr = HRESULT_FROM_WIN32(ERROR_NOT_FOUND);
        m_status.lastError = "Explorer taskbar window not found";
        return;
    }

    if (hasHardConflict(conflicts)) {
        LOG_WARN("Skipping TaskbarTap attach due to detected conflicting taskbar tool");
        std::lock_guard<std::mutex> lock(m_mutex);
        m_status.conflicts = conflicts;
        m_status.attached = false;
        m_status.lastErrorHr = E_ACCESSDENIED;
        m_status.lastError = "Conflicting taskbar customization tool detected";
        return;
    }

    if (!ws.tapModule) {
        const auto tapPath = getCurrentPluginDirectory() / L"TaskbarTap.dll";
        ws.tapModule = LoadLibraryExW(tapPath.c_str(), nullptr,
            LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS);
        if (!ws.tapModule) {
            const DWORD err = GetLastError();
            LOG_ERROR("Failed to load TaskbarTap.dll: error={}", err);
            std::lock_guard<std::mutex> lock(m_mutex);
            m_status.conflicts = conflicts;
            m_status.attached = false;
            m_status.lastErrorHr = HRESULT_FROM_WIN32(err);
            m_status.lastError = formatHresultMessage(HRESULT_FROM_WIN32(err));
            return;
        }
        ws.ensureInjected = reinterpret_cast<PfnEnsureTaskbarTapInjected>(
            GetProcAddress(ws.tapModule, "EnsureTaskbarTapInjected"));
        if (!ws.ensureInjected) {
            const DWORD err = GetLastError();
            FreeLibrary(ws.tapModule);
            ws.tapModule = nullptr;
            std::lock_guard<std::mutex> lock(m_mutex);
            m_status.conflicts = conflicts;
            m_status.attached = false;
            m_status.lastErrorHr = HRESULT_FROM_WIN32(err);
            m_status.lastError = "Missing EnsureTaskbarTapInjected export in TaskbarTap.dll";
            return;
        }
    }

    DWORD targetPid = explorerPid;
    HRESULT hr = ws.ensureInjected(primary, &targetPid);
    if (FAILED(hr)) {
        LOG_WARN("EnsureTaskbarTapInjected failed: hr=0x{:08X}", static_cast<std::uint32_t>(hr));
        std::lock_guard<std::mutex> lock(m_mutex);
        m_status.conflicts = conflicts;
        m_status.attached = false;
        m_status.lastErrorHr = hr;
        m_status.lastError = formatHresultMessage(hr);
        return;
    }

    HRESULT pipeHr = S_OK;
    HANDLE pipe = openTapPipeWithRetry(targetPid, &pipeHr);
    if (pipe == INVALID_HANDLE_VALUE) {
        LOG_WARN("Failed to open TaskbarTap pipe: hr=0x{:08X}", static_cast<std::uint32_t>(pipeHr));
        std::lock_guard<std::mutex> lock(m_mutex);
        m_status.conflicts = conflicts;
        m_status.attached = false;
        m_status.lastErrorHr = pipeHr;
        m_status.lastError = formatHresultMessage(pipeHr);
        return;
    }

    ws.pipeHandle = pipe;
    ws.attachedExplorerPid = targetPid;

    std::uint32_t remoteVersion = 0;
    TapPipeRequest verReq{};
    verReq.command = static_cast<std::uint32_t>(TapCommand::GetVersion);
    hr = sendPipeCommand(ws, verReq, &remoteVersion);
    if (FAILED(hr) || remoteVersion != TAP_API_VERSION) {
        const HRESULT finalHr = FAILED(hr) ? hr : HRESULT_FROM_WIN32(ERROR_PRODUCT_VERSION);
        LOG_WARN("TaskbarTap version handshake failed: hr=0x{:08X}, remoteVersion={}",
            static_cast<std::uint32_t>(finalHr), remoteVersion);
        detachTapInterface();
        std::lock_guard<std::mutex> lock(m_mutex);
        m_status.conflicts = conflicts;
        m_status.attached = false;
        m_status.lastErrorHr = finalHr;
        m_status.lastError = formatHresultMessage(finalHr);
        return;
    }

    TapPipeRequest watchReq{};
    watchReq.command = static_cast<std::uint32_t>(TapCommand::WatchHostProcess);
    watchReq.arg0 = GetCurrentProcessId();
    sendPipeCommand(ws, watchReq);

    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_status.conflicts = conflicts;
        m_status.monitorCount = ws.taskbars.size();
        m_status.attached = true;
        m_status.lastErrorHr = 0;
        m_status.lastError.clear();
    }

    LOG_INFO("Attached to Explorer taskbar via TaskbarTap pipe (explorerPid={}, monitors={})",
        targetPid, ws.taskbars.size());
}

void TaskbarController::restoreAllTaskbars() {
    auto& ws = threadWorkerState();
    ws.lastApplied.clear();

    if (ws.isWin11) {
        if (ws.pipeHandle != INVALID_HANDLE_VALUE) {
            TapPipeRequest req{};
            req.command = static_cast<std::uint32_t>(TapCommand::RestoreAll);
            const HRESULT hr = sendPipeCommand(ws, req);
            if (FAILED(hr)) {
                LOG_WARN("RestoreAll failed: hr=0x{:08X}", static_cast<std::uint32_t>(hr));
            }
        }
        return;
    }

    for (const auto& tb : enumerateTaskbars()) {
        SendMessageTimeoutW(tb.hwnd, WM_DWMCOMPOSITIONCHANGED, 1, 0, SMTO_ABORTIFHUNG, 300, nullptr);
        ws.restoredWin10Taskbars.insert(tb.hwnd);
    }
}

void TaskbarController::recomputeAndApply(bool forceApply) {
    auto& ws = threadWorkerState();
    ws.taskbars = enumerateTaskbars();
    if (ws.taskbars.empty()) {
        return;
    }

    TaskbarConfig configCopy;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        configCopy = m_config;
    }

    EnumWindowsContext ctx;
    ctx.selfPid = GetCurrentProcessId();
    ctx.foregroundHwnd = GetForegroundWindow();
    for (const auto& tb : ws.taskbars) {
        ctx.taskbarSet.insert(tb.hwnd);
        TaskbarMonitorState initial;
        initial.batterySaverActive = ws.energySaverActive;
        ctx.states.emplace(tb.monitor, initial);
    }

    EnumWindows(&enumWindowsCallback, reinterpret_cast<LPARAM>(&ctx));

    std::string primaryState = "desktop";
    std::string primaryMode = "normal";
    bool first = true;

    for (const auto& tb : ws.taskbars) {
        const auto stIt = ctx.states.find(tb.monitor);
        const TaskbarMonitorState monState = stIt != ctx.states.end() ? stIt->second : TaskbarMonitorState{};
        const ResolvedTaskbarAppearance resolved = resolveTaskbarAppearance(configCopy, monState, !ws.isWin11);

        if (first) {
            primaryState = taskbarStateToString(resolved.state);
            primaryMode = taskbarModeToString(resolved.mode);
            first = false;
        }

        if (!forceApply) {
            if (auto prevIt = ws.lastApplied.find(tb.hwnd); prevIt != ws.lastApplied.end() && prevIt->second.matches(resolved)) {
                continue;
            }
        }

        if (ws.isWin11) {
            if (ws.pipeHandle == INVALID_HANDLE_VALUE) {
                continue;
            }
            TapPipeRequest req{};
            req.taskbarHwnd = static_cast<std::uint64_t>(reinterpret_cast<uintptr_t>(tb.hwnd));
            req.colorAbgr = resolved.abgr;
            req.blurAmount = resolved.blurRadius / 3.0f;
            switch (resolved.mode) {
            case TaskbarMode::Normal:
                req.command = static_cast<std::uint32_t>(TapCommand::RestoreTaskbar);
                break;
            case TaskbarMode::Clear:
            case TaskbarMode::Opaque:
                req.command = static_cast<std::uint32_t>(TapCommand::SetAppearance);
                req.arg0 = static_cast<std::uint32_t>(TapBrush::SolidColor);
                break;
            case TaskbarMode::Acrylic:
                req.command = static_cast<std::uint32_t>(TapCommand::SetAppearance);
                req.arg0 = static_cast<std::uint32_t>(TapBrush::Acrylic);
                break;
            case TaskbarMode::Blur:
                req.command = static_cast<std::uint32_t>(TapCommand::SetBlur);
                break;
            }

            HRESULT hr = sendPipeCommand(ws, req);
            if (SUCCEEDED(hr)) {
                TapPipeRequest borderReq{};
                borderReq.command = static_cast<std::uint32_t>(TapCommand::SetBorderVisibility);
                borderReq.taskbarHwnd = req.taskbarHwnd;
                borderReq.arg0 = resolved.showLine ? 1u : 0u;
                sendPipeCommand(ws, borderReq);
            } else if (hr == HRESULT_FROM_WIN32(ERROR_BROKEN_PIPE) ||
                       hr == HRESULT_FROM_WIN32(ERROR_NO_DATA) ||
                       hr == HRESULT_FROM_WIN32(ERROR_PIPE_NOT_CONNECTED)) {
                LOG_WARN("TaskbarTap pipe disconnected; clearing handle for re-attach");
                detachTapInterface();
                ws.autoAttachAttempted = false;
                break;
            }
        } else if (ws.setWca) {
            if (resolved.mode == TaskbarMode::Normal) {
                if (ws.restoredWin10Taskbars.insert(tb.hwnd).second) {
                    SendMessageTimeoutW(tb.hwnd, WM_DWMCOMPOSITIONCHANGED, 1, 0, SMTO_ABORTIFHUNG, 300, nullptr);
                }
            } else {
                ws.restoredWin10Taskbars.erase(tb.hwnd);
                ACCENT_STATE accent = ACCENT_DISABLED;
                bool isAcrylic = false;
                switch (resolved.mode) {
                case TaskbarMode::Clear:
                    accent = ACCENT_ENABLE_TRANSPARENTGRADIENT;
                    break;
                case TaskbarMode::Blur:
                    accent = ACCENT_ENABLE_BLURBEHIND;
                    break;
                case TaskbarMode::Acrylic:
                    accent = ACCENT_ENABLE_ACRYLICBLURBEHIND;
                    isAcrylic = true;
                    break;
                case TaskbarMode::Opaque:
                    accent = ACCENT_ENABLE_GRADIENT;
                    break;
                default:
                    accent = ACCENT_DISABLED;
                    break;
                }

                ACCENT_POLICY policy{
                    accent,
                    static_cast<UINT>(isAcrylic ? 0 : 2),
                    static_cast<COLORREF>(resolved.abgr),
                    0,
                };
                WINDOWCOMPOSITIONATTRIBDATA data{
                    WCA_ACCENT_POLICY,
                    &policy,
                    sizeof(policy),
                };
                ws.setWca(tb.hwnd, &data);
            }
        }

        ws.lastApplied[tb.hwnd] = AppliedState{
            resolved.mode,
            resolved.abgr,
            resolved.blurRadius,
            resolved.showLine,
        };
    }

    TaskbarStatusSnapshot snapshotToNotify;
    bool stateChanged = false;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        stateChanged =
            m_status.monitorCount != ws.taskbars.size() ||
            m_status.activeState != primaryState ||
            m_status.activeMode != primaryMode;
        m_status.monitorCount = ws.taskbars.size();
        m_status.activeState = primaryState;
        m_status.activeMode = primaryMode;
        if (stateChanged) {
            snapshotToNotify = m_status;
        }
    }
    if (stateChanged) {
        notifyStateChanged(snapshotToNotify);
    }
}

} // namespace tools3000::taskbar
