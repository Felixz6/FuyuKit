#pragma once

#include "taskbar/TaskbarConfig.h"

#include <atomic>
#include <cstdint>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <vector>
#include <windows.h>

namespace tools3000::taskbar {

struct TaskbarStatusSnapshot {
    bool running = false;
    bool isWindows11 = false;
    bool attached = false;
    std::string backend = "none"; // "none" | "win11_tap" | "win10_swca"
    std::uint32_t osBuild = 0;
    std::size_t monitorCount = 0;
    std::string activeState = "desktop";
    std::string activeMode = "normal";
    std::vector<std::string> conflicts;
    std::int64_t lastErrorHr = 0;
    std::string lastError;
    TaskbarConfig config;
};

class TaskbarController {
public:
    static TaskbarController& instance();

    TaskbarController(const TaskbarController&) = delete;
    TaskbarController& operator=(const TaskbarController&) = delete;

    bool start(const TaskbarConfig& initialConfig);
    void stop();

    void updateConfig(const TaskbarConfig& newConfig);
    void restoreDefault();
    void requestReattach();

    TaskbarStatusSnapshot getSnapshot() const;

    using StateChangedCallback = std::function<void(const TaskbarStatusSnapshot&)>;
    void setStateChangedCallback(StateChangedCallback cb);

    static std::uint32_t queryWindowsBuildNumber() noexcept;
    static std::vector<std::string> detectConflicts();

private:
    TaskbarController() = default;
    ~TaskbarController();

    void workerThreadMain(std::uint32_t osBuild);
    static LRESULT CALLBACK workerWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);
    static void CALLBACK winEventProc(
        HWINEVENTHOOK hook,
        DWORD event,
        HWND hwnd,
        LONG idObject,
        LONG idChild,
        DWORD eventThread,
        DWORD eventTime);

    void postRefresh();
    void handleWorkerMessage(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);
    void attachIfNeeded();
    void detachTapInterface() noexcept;
    void recomputeAndApply(bool forceApply);
    void restoreAllTaskbars();
    void notifyStateChanged(const TaskbarStatusSnapshot& snap) const;

    mutable std::mutex m_mutex;
    TaskbarConfig m_config;
    TaskbarStatusSnapshot m_status;
    StateChangedCallback m_stateChangedCb;

    std::thread m_workerThread;
    std::atomic<bool> m_running{false};
    std::atomic<bool> m_refreshQueued{false};
    std::atomic<DWORD> m_workerThreadId{0};
    std::atomic<HWND> m_workerHwnd{nullptr};

    static inline std::atomic<TaskbarController*> s_activeInstance{nullptr};
};

} // namespace tools3000::taskbar
