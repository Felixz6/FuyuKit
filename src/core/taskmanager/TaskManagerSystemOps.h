#pragma once
// ─────────────────────────────────────────────────────────────────────────────
// TaskManagerSystemOps.h — 任务管理器二期系统级能力 (Tools3000Core)
//
// 职责:
//   1. Windows 服务管理 (SCM API: 枚举/启停/重启/修改启动类型)
//   2. 开机启动项管理 (HKCU/HKLM Run + StartupFolder + StartupApproved 无损启停/删除)
//   3. 历史性能回溯 (JSONL 环形滚动存储 + 峰值保留降采样 + 时段最忙进程归因)
//   4. 系统级集成 (IFEO 替换系统任务管理器 Ctrl+Shift+Esc + 运行新任务)
// ─────────────────────────────────────────────────────────────────────────────

#ifndef TOOLS3000_CORE_TASKMANAGER_TASKMANAGERSYSTEMOPS_H
#define TOOLS3000_CORE_TASKMANAGER_TASKMANAGERSYSTEMOPS_H

#include "core/taskmanager/TaskManagerEngine.h"
#include "core/utils/Export.h"

#include <cstdint>
#include <mutex>
#include <string>
#include <string_view>
#include <utility>
#include <vector>
#include <nlohmann/json.hpp>

namespace tools3000::core {

struct TaskServiceEntry {
    std::string serviceName;
    std::string displayName;
    std::string status;     // "running" | "stopped" | "paused" | "starting" | "stopping" | "unknown"
    std::string startType;  // "auto" | "manual" | "disabled" | "unknown"
    uint32_t pid = 0;
    std::string binaryPath;
};

struct TaskStartupItem {
    std::string id;         // "<location>|<name>"
    std::string name;
    std::string command;
    std::string location;   // "hkcu_run" | "hklm_run" | "hklm_run32" | "startup_user" | "startup_common"
    bool enabled = true;
};

struct TaskHistoryTopProc {
    uint32_t pid = 0;
    std::string name;
    double cpuPct = 0.0;
    uint64_t memBytes = 0;
};

struct TaskHistoryPoint {
    uint64_t epochMs = 0;
    double cpuPct = 0.0;
    double memPct = 0.0;
    uint64_t diskReadBps = 0;
    uint64_t diskWriteBps = 0;
    uint64_t netRecvBps = 0;
    uint64_t netSendBps = 0;
    double gpuPct = 0.0;
    std::vector<TaskHistoryTopProc> topProcs;
};

class TOOLS3000CORE_API TaskManagerSystemOps {
public:
    static TaskManagerSystemOps& instance();

    // ── 1. Windows 服务管理 ──────────────────────────────────────────────────
    std::vector<TaskServiceEntry> collectServices();
    static nlohmann::json servicesToJson(const std::vector<TaskServiceEntry>& services);
    bool controlService(const std::string& serviceName, const std::string& action, std::string& outError);
    bool setServiceStartType(const std::string& serviceName, const std::string& startType, std::string& outError);

    // ── 2. 开机启动项管理 ────────────────────────────────────────────────────
    std::vector<TaskStartupItem> collectStartupItems();
    static nlohmann::json startupItemsToJson(const std::vector<TaskStartupItem>& items);
    bool setStartupItemEnabled(const std::string& itemId, bool enabled, std::string& outError);
    bool deleteStartupItem(const std::string& itemId, std::string& outError);

    // ── 3. 历史性能回溯 ──────────────────────────────────────────────────────
    void recordHistorySample(const TaskSnapshotResult& snapshot);
    std::vector<TaskHistoryPoint> queryHistory(int rangeMinutes, int maxPoints = 240);
    static nlohmann::json historyToJson(const std::vector<TaskHistoryPoint>& points);
    bool clearHistory();

    // ── 4. 系统级集成 (替换任务管理器 & 运行新任务) ──────────────────────────
    bool isSystemTaskManagerReplaced();
    bool setReplaceSystemTaskManager(bool enabled, std::string& outError);
    bool runNewTask(const std::string& commandLine, bool runAsAdmin, std::string& outError);

    // ── 纯函数可测核心 ───────────────────────────────────────────────────────
    static bool decodeStartupApprovedEnabled(const uint8_t* data, size_t len) noexcept;
    static std::vector<TaskHistoryPoint> downsampleHistoryPoints(
        const std::vector<TaskHistoryPoint>& raw, size_t maxPoints);
    static std::pair<std::wstring, std::wstring> splitCommandLineForShellExecute(
        std::wstring_view rawCmd);

private:
    TaskManagerSystemOps() = default;
    ~TaskManagerSystemOps() = default;
    TaskManagerSystemOps(const TaskManagerSystemOps&) = delete;
    TaskManagerSystemOps& operator=(const TaskManagerSystemOps&) = delete;

    std::mutex m_historyMutex;
    uint64_t m_lastRecordedEpochMs = 0;
    size_t m_writesSinceCompact = 0;
};

}  // namespace tools3000::core

#endif  // TOOLS3000_CORE_TASKMANAGER_TASKMANAGERSYSTEMOPS_H
