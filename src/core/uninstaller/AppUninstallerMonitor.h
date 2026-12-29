#pragma once
// ─────────────────────────────────────────────────────────────────────────────
// AppUninstallerMonitor.h — 零驱动混合安装追踪引擎 (Install Monitor)
//
// 架构特性:
//   1. 零驱动 / 零注入 / 零后台常驻: 仅在用户主动选定安装包后启动监听线程，安装完成
//      或用户取消后立即 CancelIoEx + join 回收全部线程，恢复 0 后台占用。
//   2. 混合采集: 安装期间按需开启 ReadDirectoryChangesW 捕获新增文件/目录/快捷方式；
//      配合注册表 (Uninstall / Software / Classes / Run / App Paths / FirewallRules)、
//      Windows 服务与计划任务的安装前后快照 diff。
//   3. 噪音过滤与目录折叠: 自动过滤 Temp/缓存/日志/系统更新/FuyuKit 自身写入，将新建
//      根目录下的海量文件折叠为单条高置信目录记录，避免残留审查界面爆炸。
//   4. 安全融合: 追踪日志保存于 <AppDataDirectory>/uninstaller_traces/<id>.json，
//      卸载扫描时优先融合，并继续复用受保护黑名单、回收站、.reg 备份与占用解锁。
// ─────────────────────────────────────────────────────────────────────────────

#ifndef TOOLS3000_CORE_UNINSTALLER_APPUNINSTALLERMONITOR_H
#define TOOLS3000_CORE_UNINSTALLER_APPUNINSTALLERMONITOR_H

#include "core/uninstaller/AppUninstallerEngine.h"

#include <atomic>
#include <cstdint>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>
#include <vector>
#include <nlohmann/json.hpp>

namespace tools3000::core {

struct RegValueSnapshotEntry {
    std::string fullKey;      // e.g. "HKCU\\Software\\Microsoft\\Windows\\CurrentVersion\\Run"
    std::string valueName;
    std::string registryView; // "64" | "32"
    std::string category;     // "startup" | "firewall"
    bool requiresAdmin = false;

    bool operator==(const RegValueSnapshotEntry& o) const {
        return fullKey == o.fullKey && valueName == o.valueName && registryView == o.registryView;
    }
};

struct InstallSourceInfo {
    std::string sourceType;    // "" | "downloader"
    std::string sourceUrl;     // sanitized http/https URL (credentials stripped)
    std::string sourcePageUrl; // sanitized http/https page URL
    std::string sourceDomain;  // extracted lowercase hostname
    std::string sourceBrowser; // optional browser label
    uint64_t downloadTaskId = 0;
};

struct InstallTraceSummary {
    std::string traceId;
    std::string appId;
    std::string appName;
    std::string publisher;
    std::string installLocation;
    std::string installerPath;
    std::string createdAt;
    uint64_t durationMs = 0;
    uint32_t itemCount = 0;
    bool overflowed = false;
    std::string sourceType;
    std::string sourceUrl;
    std::string sourcePageUrl;
    std::string sourceDomain;
    std::string sourceBrowser;
    uint64_t downloadTaskId = 0;
};

struct InstallTraceRecord {
    InstallTraceSummary summary;
    std::vector<LeftoverItem> items;
};

struct InstallMonitorState {
    std::string status = "idle"; // "idle" | "snapshotting" | "monitoring" | "diffing" | "saved" | "cancelled" | "error"
    std::string installerPath;
    std::string installerName;
    uint64_t elapsedMs = 0;
    uint64_t rawEventCount = 0;
    uint32_t watchCount = 0;
    bool overflowed = false;
    bool hasSavedTrace = false;
    InstallTraceSummary savedTrace;
    std::string error;
};

class TOOLS3000CORE_API AppUninstallerMonitor {
public:
    static AppUninstallerMonitor& instance();

    // ── 安装追踪会话控制 ────────────────────────────────────────────────────
    bool start(const std::string& installerUtf8Path,
               const std::string& extraWatchDirUtf8,
               std::string& outError);
    bool startWithSource(const std::string& installerUtf8Path,
                         const std::string& extraWatchDirUtf8,
                         const InstallSourceInfo& sourceInfo,
                         std::string& outError);
    InstallMonitorState finishAndSave();
    InstallMonitorState cancel();
    InstallMonitorState getState() const;
    bool isRunning() const;

    // ── 追踪日志持久化与查询 ────────────────────────────────────────────────
    static std::wstring getTraceDirectory();
    static std::vector<InstallTraceSummary> listTraces();
    static bool findTraceForApp(const InstalledAppItem& app, InstallTraceRecord& outRecord);
    static bool deleteTrace(const std::string& traceId, std::string& outError);
    static bool openTracesFolder(std::string& outError);

    // ── JSON 序列化 ─────────────────────────────────────────────────────────
    static nlohmann::json summaryToJson(const InstallTraceSummary& s);
    static nlohmann::json stateToJson(const InstallMonitorState& st);

    // ── 纯函数可测核心 ──────────────────────────────────────────────────────
    static bool isNoisePath(std::wstring_view absPath);
    static bool isNoiseRegistryKey(std::wstring_view fullKeyPath);
    static std::vector<std::wstring> collapseTrackedPaths(const std::vector<std::wstring>& rawPaths,
                                                          size_t maxResults = 400);
    static std::vector<std::string> diffSnapshotStrings(const std::vector<std::string>& before,
                                                        const std::vector<std::string>& after);
    static std::vector<RegValueSnapshotEntry> diffSnapshotValues(
        const std::vector<RegValueSnapshotEntry>& before,
        const std::vector<RegValueSnapshotEntry>& after);
    static int pickBestNewAppIndex(const std::vector<InstalledAppItem>& newApps,
                                   std::wstring_view installerStem,
                                   const std::vector<std::wstring>& trackedPaths);
    static std::string classifyTrackedFileCategory(std::wstring_view absPath,
                                                   std::wstring_view installLocationNorm);
    static std::string extractSafeHttpUrl(std::string_view rawUrl);
    static std::string extractUrlDomain(std::string_view safeUrl);
    static bool buildTraceRecordJson(const InstallTraceRecord& record, nlohmann::json& outJson);
    static bool parseTraceRecordJson(const nlohmann::json& obj, InstallTraceRecord& outRecord);

private:
    AppUninstallerMonitor() = default;
    ~AppUninstallerMonitor();
    AppUninstallerMonitor(const AppUninstallerMonitor&) = delete;
    AppUninstallerMonitor& operator=(const AppUninstallerMonitor&) = delete;

    void joinWorkerThread();
    void pushStateEvent(const InstallMonitorState& st);

    struct WatcherContext;
    struct SessionSnapshot;

    void runSession(std::wstring installerPath,
                    std::vector<std::wstring> watchDirs,
                    InstallSourceInfo sourceInfo);

    mutable std::mutex m_stateMutex;
    InstallMonitorState m_state;
    std::atomic<bool> m_running{false};
    std::atomic<bool> m_finishRequested{false};
    std::atomic<bool> m_cancelRequested{false};
    std::atomic<uint64_t> m_rawEvents{0};
    std::atomic<bool> m_overflowed{false};
    uint64_t m_sessionStartTick = 0;

    void* m_stopEvent = nullptr; // HANDLE
    std::thread m_sessionThread;
};

}  // namespace tools3000::core

#endif  // TOOLS3000_CORE_UNINSTALLER_APPUNINSTALLERMONITOR_H
