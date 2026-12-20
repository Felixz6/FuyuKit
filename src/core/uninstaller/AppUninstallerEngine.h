#pragma once
// ─────────────────────────────────────────────────────────────────────────────
// AppUninstallerEngine.h — 原生 C++20 零常驻软件卸载与残留清理引擎 (Tools3000Core)
//
// 架构特性:
//   1. 零常驻后台线程: 所有枚举、体积计算、卸载与残留扫描严格按需触发，严守 DEMAND_START
//      不主动唤醒 FuyuKit_Service.exe 搜索服务。
//   2. 双源应用管理: 支持传统 Win32 (HKLM/WOW6432Node/HKCU Uninstall) 与微软商店
//      UWP/MSIX (WinRT PackageManager)。
//   3. 安全防护优先: 受保护路径与注册表根键硬黑名单、通用厂商名防误删、置信度分级
//      (仅 High 默认勾选)、文件默认移入回收站、注册表删除前自动导出 UTF-16LE .reg 备份。
//   4. 占用联动解锁: 复用 FileLocksmithEngine 检出占用进程，支持安全解锁、重启资源管理器
//      与登记重启后删除 (MOVEFILE_DELAY_UNTIL_REBOOT)。
// ─────────────────────────────────────────────────────────────────────────────

#ifndef TOOLS3000_CORE_UNINSTALLER_APPUNINSTALLERENGINE_H
#define TOOLS3000_CORE_UNINSTALLER_APPUNINSTALLERENGINE_H

#include "core/utils/Export.h"

#include <cstdint>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>
#include <nlohmann/json.hpp>

namespace tools3000::core {

struct InstalledAppItem {
    std::string id;
    std::string source;               // "win32" | "msix"
    std::string name;
    std::string publisher;
    std::string version;
    std::string installDate;          // "YYYY-MM-DD" or ""
    std::string installDateRaw;
    int64_t installTimestamp = 0;     // Unix epoch milliseconds (for exact same-day sorting)
    uint64_t estimatedSizeBytes = 0;
    bool sizeComputed = false;
    std::string arch;                 // "x64" | "x86" | "arm64" | "neutral" | ""
    std::string installLocation;
    std::string displayIcon;
    std::string uninstallString;
    std::string quietUninstallString;
    std::string urlInfoAbout;
    std::string helpLink;
    std::string registryHive;         // "HKLM" | "HKCU"
    std::string registryView;         // "64" | "32"
    std::string registryKeyPath;      // e.g. "SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\Uninstall\\Foo"
    std::string registrySubkey;
    std::string packageFullName;
    std::string packageFamilyName;
    bool isSystemComponent = false;
    bool isUpdate = false;
    bool isOrphaned = false;
    bool canQuietUninstall = false;
    bool isNonRemovable = false;
    bool requiresAdmin = false;
    bool hasTrace = false;
    std::string traceId;
};

struct NormalizedCommand {
    std::wstring exePath;
    std::wstring args;
    bool isMsiExec = false;
    bool valid = false;
};

struct LeftoverItem {
    std::string id;
    std::string kind;                 // "file" | "dir" | "shortcut" | "reg_key" | "reg_value" | "service" | "task"
    std::string category;             // "install_dir" | "appdata_roaming" | "appdata_local" | "appdata_locallow" | "program_data" | "program_files" | "shortcuts" | "temp" | "user_data" | "registry" | "classes" | "startup" | "app_paths" | "mui_cache" | "firewall" | "scheduled_task" | "service"
    std::string path;                 // filesystem path or full registry key path ("HKCU\\Software\\...")
    std::string valueName;            // registry value name or Windows service name
    std::string registryView;         // "64" | "32" | ""
    uint64_t sizeBytes = 0;
    std::string confidence;           // "high" | "medium" | "low"
    std::string reason;               // "uninstall_key" | "exact_install_location" | "exact_path_ref" | "exact_name_match" | "fuzzy_name_match" | "service_path_ref"
    bool defaultSelected = false;
    bool requiresAdmin = false;
};

struct LeftoverScanResult {
    std::string appId;
    std::string appName;
    uint64_t elapsedMs = 0;
    uint64_t totalBytes = 0;
    bool usedSearchIndex = false;
    bool hasTrace = false;
    uint32_t traceItemCount = 0;
    std::vector<LeftoverItem> items;
};

struct LockedProcessBrief {
    uint32_t pid = 0;
    std::string exeName;
    std::string displayName;
    std::string risk;                 // "normal" | "explorer" | "critical"
};

struct CleanupItemOutcome {
    std::string id;
    std::string path;
    std::string kind;
    std::string status;               // "deleted" | "locked" | "failed" | "skipped" | "scheduled_reboot"
    uint64_t freedBytes = 0;
    std::string error;
    std::vector<LockedProcessBrief> lockedBy;
};

struct CleanupResult {
    uint32_t deletedCount = 0;
    uint32_t lockedCount = 0;
    uint32_t failedCount = 0;
    uint32_t skippedCount = 0;
    uint64_t freedBytes = 0;
    std::string backupRegPath;
    std::vector<CleanupItemOutcome> items;
};

struct UninstallRunResult {
    bool success = false;
    bool cancelled = false;
    bool timedOut = false;
    bool usedQuiet = false;
    bool isMsix = false;
    bool stillInstalled = false;
    uint32_t exitCode = 0;
    std::string error;
};

class TOOLS3000CORE_API AppUninstallerEngine {
public:
    static AppUninstallerEngine& instance();

    // ── 应用枚举与按需体积计算 ──────────────────────────────────────────────
    std::vector<InstalledAppItem> enumerateApps(bool includeSystemComponents = false,
                                                bool includeUpdates = false);
    std::vector<std::pair<std::string, uint64_t>> computeAppSizes(const std::vector<std::string>& appIds);
    bool findAppById(const std::string& appId, InstalledAppItem& outItem);
    void invalidateCache();

    // ── 卸载 / 残留扫描 / 安全清理 ──────────────────────────────────────────
    UninstallRunResult runUninstall(const std::string& appId,
                                    bool quiet = false,
                                    uint32_t waitTimeoutMs = 180000);
    LeftoverScanResult scanLeftovers(const InstalledAppItem& app);
    LeftoverScanResult scanLeftoversById(const std::string& appId);
    CleanupResult cleanupLeftovers(const std::vector<LeftoverItem>& items,
                                   bool useRecycleBin = true,
                                   bool createRegBackup = true);

    // ── 辅助系统操作 ────────────────────────────────────────────────────────
    bool removeBrokenEntry(const std::string& appId, std::string& outBackupPath, std::string& outError);
    bool scheduleDeleteOnReboot(const std::string& utf8Path, std::string& outError);
    bool openInstallFolder(const std::string& utf8Path, std::string& outError);
    bool openRegistryKey(const std::string& fullKeyPath, std::string& outError);
    bool searchOnline(const std::string& name, const std::string& publisher, std::string& outError);
    bool openBackupFolder(std::string& outError);
    bool exportReport(const std::vector<InstalledAppItem>& apps,
                      const std::string& format,
                      std::string& outFilePath,
                      std::string& outError);
    nlohmann::json batchGetIcons(const nlohmann::json& items);

    // ── JSON 序列化 ─────────────────────────────────────────────────────────
    static nlohmann::json appToJson(const InstalledAppItem& item);
    static nlohmann::json appsToJson(const std::vector<InstalledAppItem>& items);
    static nlohmann::json leftoverToJson(const LeftoverItem& item);
    static nlohmann::json scanResultToJson(const LeftoverScanResult& res);
    static nlohmann::json cleanupResultToJson(const CleanupResult& res);
    static nlohmann::json uninstallResultToJson(const UninstallRunResult& res);
    static bool leftoverFromJson(const nlohmann::json& obj, LeftoverItem& outItem);

    // ── 纯函数可测核心 ──────────────────────────────────────────────────────
    static std::string normalizeInstallDate(std::wstring_view raw);
    static NormalizedCommand normalizeUninstallCommand(std::wstring_view rawCmd);
    static std::wstring stripIconLocation(std::wstring_view raw);
    static bool isProtectedPath(std::wstring_view absPath,
                                const std::vector<std::wstring>& extraProtectedPaths = {});
    static bool isReadableSizeDirectory(std::wstring_view absPath);
    static std::wstring inferInstallDirectory(const InstalledAppItem& app);
    static bool isProtectedRegistryKey(std::wstring_view fullKeyPath);
    static bool isGenericVendorToken(std::wstring_view token);
    static std::string classifyLeftoverConfidence(const InstalledAppItem& app,
                                                  std::wstring_view candidateName,
                                                  bool isExactInstallLocation,
                                                  bool isExactPathRef,
                                                  bool isVendorAndProductPair);
    static bool detectOrphanedUninstallEntry(const InstalledAppItem& app);
    static bool matchesAppSearch(const InstalledAppItem& app, std::string_view queryLower);
    static std::string escapeCsvCell(std::string_view cell);
    static std::string formatAppsAsCsv(const std::vector<InstalledAppItem>& apps);
    static std::string escapeHtml(std::string_view text);
    static std::string formatAppsAsHtml(const std::vector<InstalledAppItem>& apps);
    static std::string escapeRegString(std::wstring_view value);
    static std::string formatRegDword(uint32_t value);
    static std::string formatRegBinary(const std::string& typePrefix,
                                       const uint8_t* data,
                                       size_t len);
    static std::string sanitizeFilenameComponent(std::string_view raw);
    static std::wstring buildOnlineSearchUrl(std::string_view name, std::string_view publisher);

    // ── 内部共用：由 AppUninstallerScanner.cpp 实现 ──────────────────────────
    static std::wstring getBackupDirectory();
    static bool parseFullRegistryPath(std::wstring_view fullPath,
                                      void*& outRootKey,
                                      std::wstring& outHiveName,
                                      std::wstring& outSubKey);
    static bool writeRegBackupFile(const std::vector<LeftoverItem>& regItems,
                                   std::wstring_view label,
                                   std::string& outFilePath,
                                   std::string& outError);

private:
    AppUninstallerEngine() = default;
    ~AppUninstallerEngine() = default;
    AppUninstallerEngine(const AppUninstallerEngine&) = delete;
    AppUninstallerEngine& operator=(const AppUninstallerEngine&) = delete;

    std::vector<InstalledAppItem> enumerateWin32Apps(bool includeSystemComponents,
                                                     bool includeUpdates);
    std::vector<InstalledAppItem> enumerateMsixApps(bool includeSystemComponents);
    bool isAppStillPresent(const InstalledAppItem& app) const;

    mutable std::mutex m_cacheMutex;
    std::vector<InstalledAppItem> m_cachedApps;
};

}  // namespace tools3000::core

#endif  // TOOLS3000_CORE_UNINSTALLER_APPUNINSTALLERENGINE_H
