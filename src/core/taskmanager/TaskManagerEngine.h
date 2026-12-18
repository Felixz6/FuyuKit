#pragma once
// ─────────────────────────────────────────────────────────────────────────────
// TaskManagerEngine.h — 原生 C++20 任务管理器与系统性能遥测引擎 (Tools3000Core)
//
// 职责:
//   1. 零常驻后台线程：按需采集进程列表（含 CPU%、内存、I/O、父子进程树、窗口分组、
//      优先级、EcoQoS 效率模式与安全风险分级）。
//   2. 实时性能遥测：CPU 总览与每逻辑核心利用率、内存、物理磁盘吞吐、网络接口速率、GPU 显存与利用率。
//   3. 网络连接与端口：TCP/UDP (IPv4/IPv6) 端口占用与归属进程查询、一键断开 TCP 连接。
//   4. 进程控制：单个/批量结束进程、递归结束进程树、调整优先级、开关效率模式、定位文件位置。
//   5. 复用 FileLocksmithEngine 提供文件占用查询与安全解锁能力。
// ─────────────────────────────────────────────────────────────────────────────

#ifndef TOOLS3000_CORE_TASKMANAGER_TASKMANAGERENGINE_H
#define TOOLS3000_CORE_TASKMANAGER_TASKMANAGERENGINE_H

#include "core/utils/Export.h"

#include <windows.h>
#include <cstdint>
#include <mutex>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>
#include <nlohmann/json.hpp>

namespace tools3000::core {

struct TaskProcessEntry {
    uint32_t pid = 0;
    uint32_t parentPid = 0;
    std::string name;
    std::string displayName;
    std::string exePath;
    std::string windowTitle;
    std::string category;     // "app" | "background" | "windows"
    std::string priority;     // "realtime" | "high" | "above_normal" | "normal" | "below_normal" | "idle" | "unknown"
    std::string risk;         // "normal" | "explorer" | "critical"
    double cpuPercent = 0.0;
    double gpuPercent = 0.0;
    uint64_t workingSetBytes = 0;
    uint64_t privateBytes = 0;
    uint64_t ioReadBytesPerSec = 0;
    uint64_t ioWriteBytesPerSec = 0;
    uint32_t threadCount = 0;
    uint32_t handleCount = 0;
    bool hasWindow = false;
    bool efficiencyMode = false;
};

struct TaskDiskPerfEntry {
    uint32_t index = 0;
    std::string name;
    std::string model;
    std::string mediaType;
    std::string driveLetters;
    uint64_t capacityBytes = 0;
    uint64_t readBytesPerSec = 0;
    uint64_t writeBytesPerSec = 0;
    double activeTimePct = 0.0;
    double avgResponseMs = 0.0;
    bool isSystemDisk = false;
    bool hasPageFile = false;
};

struct TaskNetAdapterPerfEntry {
    std::string name;
    std::string description;
    std::string connectionType;
    std::string ipv4;
    std::string ipv6;
    std::string dnsSuffix;
    uint64_t linkSpeedMbps = 0;
    uint64_t recvBytesPerSec = 0;
    uint64_t sendBytesPerSec = 0;
};

struct TaskPerformanceSnapshot {
    // CPU
    std::string cpuName;
    double cpuUsagePct = 0.0;
    std::vector<double> perCoreUsagePct;
    uint32_t sockets = 1;
    uint32_t physicalCores = 0;
    uint32_t logicalCores = 0;
    uint32_t baseMhz = 0;
    uint32_t currentMhz = 0;
    bool virtualizationEnabled = false;
    uint64_t l1CacheBytes = 0;
    uint64_t l2CacheBytes = 0;
    uint64_t l3CacheBytes = 0;
    uint32_t processCount = 0;
    uint32_t threadCount = 0;
    uint32_t handleCount = 0;
    uint64_t uptimeSeconds = 0;

    // Memory
    uint64_t memTotalBytes = 0;
    uint64_t memUsedBytes = 0;
    uint64_t memAvailableBytes = 0;
    double memUsagePct = 0.0;
    uint64_t memCommittedBytes = 0;
    uint64_t memCommitLimitBytes = 0;
    uint64_t memCachedBytes = 0;
    uint64_t memPagedPoolBytes = 0;
    uint64_t memNonPagedPoolBytes = 0;
    uint32_t memSpeedMTs = 0;
    uint32_t memSlotsUsed = 0;
    uint32_t memSlotsTotal = 0;
    std::string memFormFactor;
    uint64_t memHardwareReservedBytes = 0;

    // Disk
    uint64_t diskReadBytesPerSec = 0;
    uint64_t diskWriteBytesPerSec = 0;
    double diskActiveTimePct = 0.0;
    double diskAvgResponseMs = 0.0;
    std::vector<TaskDiskPerfEntry> disks;

    // Network
    uint64_t netRecvBytesPerSec = 0;
    uint64_t netSendBytesPerSec = 0;
    std::vector<TaskNetAdapterPerfEntry> adapters;

    // GPU
    std::string gpuName;
    double gpuUsagePct = 0.0;
    bool gpuUsageAvailable = false;
    uint64_t gpuDedicatedUsedBytes = 0;
    uint64_t gpuDedicatedTotalBytes = 0;
    uint64_t gpuSharedUsedBytes = 0;
    uint64_t gpuSharedTotalBytes = 0;
    int32_t gpuTempC = 0;
    bool gpuTempAvailable = false;
    double gpuPowerWatts = 0.0;
    bool gpuPowerAvailable = false;
    uint32_t gpuFanPct = 0;
    bool gpuFanAvailable = false;
    std::string gpuDriverVersion;
    std::string gpuDriverDate;
    std::string gpuDirectXVersion;
    std::string gpuPciLocation;
};

struct TaskConnectionEntry {
    std::string protocol;     // "TCP" | "TCP6" | "UDP" | "UDP6"
    std::string localAddr;
    uint16_t localPort = 0;
    std::string remoteAddr;
    uint16_t remotePort = 0;
    std::string state;
    uint32_t pid = 0;
    std::string processName;
};

struct TaskSnapshotResult {
    uint64_t timestampMs = 0;
    bool isElevated = false;
    TaskPerformanceSnapshot performance;
    std::vector<TaskProcessEntry> processes;
};

struct TaskTerminateFailure {
    uint32_t pid = 0;
    std::string error;
};

struct TaskTerminateBatchResult {
    bool ok = false;
    std::vector<uint32_t> succeededPids;
    std::vector<TaskTerminateFailure> failed;
};

class TOOLS3000CORE_API TaskManagerEngine {
public:
    static TaskManagerEngine& instance();

    /// 采集一次完整快照（性能遥测 + 进程列表）
    TaskSnapshotResult collectSnapshot();

    /// 采集当前 TCP/UDP (IPv4 + IPv6) 连接与端口列表
    std::vector<TaskConnectionEntry> collectConnections();

    /// 将快照序列化为 IPC JSON 对象
    static nlohmann::json snapshotToJson(const TaskSnapshotResult& snapshot);

    /// 将连接列表序列化为 IPC JSON 数组
    static nlohmann::json connectionsToJson(const std::vector<TaskConnectionEntry>& connections);

    /// 单个或批量结束进程（支持递归结束进程树，内置系统关键进程护栏）
    TaskTerminateBatchResult terminateProcesses(const std::vector<uint32_t>& pids, bool killTree);

    /// 调整进程优先级 ("realtime" | "high" | "above_normal" | "normal" | "below_normal" | "idle")
    bool setProcessPriority(uint32_t pid, const std::string& priority, std::string& outError);

    /// 开关进程效率模式 (EcoQoS)
    bool setProcessEfficiencyMode(uint32_t pid, bool enabled, std::string& outError);

    /// 在资源管理器中选中进程对应的可执行文件
    bool openProcessLocation(uint32_t pid, std::string& outError);

    /// 断开指定的 IPv4 TCP 连接 (SetTcpEntry DELETE_TCB)
    bool closeTcpConnection(const std::string& localAddr,
                            uint16_t localPort,
                            const std::string& remoteAddr,
                            uint16_t remotePort,
                            std::string& outError);

    /// 清理内部增量采样缓存（窗口关闭释放内存时调用）
    void resetCaches();

    // ── 纯函数可测核心（供单元测试直接验证边界条件）────────────────────────────

    /// 计算单进程归一化 CPU 占用百分比 [0, 100]
    static double computeCpuPercent(uint64_t deltaKernel100ns,
                                    uint64_t deltaUser100ns,
                                    uint64_t deltaWall100ns,
                                    uint32_t logicalCores) noexcept;

    /// 计算单个逻辑核利用率百分比 [0, 100]
    static double computeCoreUtilization(uint64_t deltaIdle100ns,
                                         uint64_t deltaKernel100ns,
                                         uint64_t deltaUser100ns) noexcept;

    /// 判定进程视图分组 ("app" | "background" | "windows")
    static std::string classifyProcessCategory(uint32_t pid,
                                               bool hasVisibleWindow,
                                               std::wstring_view exeName,
                                               std::wstring_view exePath,
                                               std::wstring_view windowsDir);

    /// 将 MIB_TCP_STATE 枚举转为规范字符串
    static std::string tcpStateToString(uint32_t state);

    /// 依据 (pid, parentPid) 边集递归收集目标根进程及其全部后代 PID（按自底向上终止顺序返回）
    static std::vector<uint32_t> collectDescendantPids(
        const std::vector<std::pair<uint32_t, uint32_t>>& pidParentPairs,
        const std::vector<uint32_t>& rootPids);

private:
    TaskManagerEngine();
    ~TaskManagerEngine();
    TaskManagerEngine(const TaskManagerEngine&) = delete;
    TaskManagerEngine& operator=(const TaskManagerEngine&) = delete;

    struct PrevProcSample {
        uint64_t createTime = 0;
        uint64_t kernelTime = 0;
        uint64_t userTime = 0;
        uint64_t ioReadBytes = 0;
        uint64_t ioWriteBytes = 0;
    };

    struct CachedPathEntry {
        uint64_t createTime = 0;
        std::wstring exePathW;
        std::string exePathUtf8;
    };

    struct PrevCoreSample {
        uint64_t idleTime = 0;
        uint64_t kernelTime = 0;
        uint64_t userTime = 0;
    };

    struct PrevDiskSample {
        int64_t bytesRead = 0;
        int64_t bytesWritten = 0;
        int64_t readTime = 0;
        int64_t writeTime = 0;
        int64_t queryTime = 0;
        uint32_t readCount = 0;
        uint32_t writeCount = 0;
    };

    struct CachedDiskStaticInfo {
        std::string model;
        std::string mediaType;
        std::string driveLetters;
        uint64_t capacityBytes = 0;
        bool isSystemDisk = false;
        bool hasPageFile = false;
    };

    struct PrevNetSample {
        uint64_t inOctets = 0;
        uint64_t outOctets = 0;
    };

    void ensureStaticHardwareInfoLocked();
    void collectCpuTelemetryLocked(TaskPerformanceSnapshot& out, uint64_t nowMs);
    void collectMemoryTelemetryLocked(TaskPerformanceSnapshot& out);
    void collectDiskTelemetryLocked(TaskPerformanceSnapshot& out, double deltaSec);
    void collectNetworkTelemetryLocked(TaskPerformanceSnapshot& out, double deltaSec);
    void collectGpuTelemetryLocked(
        TaskPerformanceSnapshot& out,
        std::unordered_map<uint32_t, double>& outPidGpuPct);

    std::mutex m_mutex;
    bool m_staticInfoInitialized = false;
    std::string m_cpuName;
    std::wstring m_windowsDirLower;
    uint32_t m_sockets = 1;
    uint32_t m_physicalCores = 1;
    uint32_t m_logicalCores = 1;
    uint32_t m_baseMhz = 0;
    bool m_virtualizationEnabled = false;
    uint64_t m_l1CacheBytes = 0;
    uint64_t m_l2CacheBytes = 0;
    uint64_t m_l3CacheBytes = 0;
    uint32_t m_memSpeedMTs = 0;
    uint32_t m_memSlotsUsed = 0;
    uint32_t m_memSlotsTotal = 0;
    std::string m_memFormFactor;
    uint64_t m_physicallyInstalledMemBytes = 0;
    std::unordered_map<uint32_t, CachedDiskStaticInfo> m_diskStaticCache;
    std::string m_gpuDriverVersion;
    std::string m_gpuDriverDate;
    std::string m_gpuDirectXVersion;
    std::string m_gpuPciLocation;
    bool m_gpuStaticQueried = false;

    uint64_t m_prevSnapshotTickMs = 0;
    std::unordered_map<uint32_t, PrevProcSample> m_prevProcSamples;
    std::unordered_map<uint32_t, CachedPathEntry> m_pathCache;
    std::vector<PrevCoreSample> m_prevCoreSamples;
    std::unordered_map<uint32_t, PrevDiskSample> m_prevDiskSamples;
    std::unordered_map<uint64_t, PrevNetSample> m_prevNetSamples;

    // 动态加载的 PDH GPU / CPU 实时频率计数器句柄（不透明指针，零头文件污染）
    HMODULE m_pdhModule = nullptr;
    void* m_pdhQuery = nullptr;
    void* m_pdhGpuCounter = nullptr;
    void* m_pdhCpuPerfCounter = nullptr;
    bool m_pdhGpuInitAttempted = false;
    bool m_pdhGpuPrimed = false;

    // 动态加载的 NVIDIA NVML 句柄（系统显卡驱动自带 nvml.dll，零额外内核驱动）
    HMODULE m_nvmlModule = nullptr;
    void* m_nvmlDevice = nullptr;
    bool m_nvmlInitAttempted = false;
    bool m_nvmlInitialized = false;
};

}  // namespace tools3000::core

#endif  // TOOLS3000_CORE_TASKMANAGER_TASKMANAGERENGINE_H
