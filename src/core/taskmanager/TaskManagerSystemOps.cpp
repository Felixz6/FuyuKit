// ─────────────────────────────────────────────────────────────────────────────
// TaskManagerSystemOps.cpp — 任务管理器二期系统级能力实现
// ─────────────────────────────────────────────────────────────────────────────

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include "core/taskmanager/TaskManagerSystemOps.h"

#include "core/logger/Logger.h"
#include "core/utils/WinUtils.h"

#include <shellapi.h>
#include <shlobj.h>

#include <algorithm>
#include <chrono>
#include <cwctype>
#include <filesystem>
#include <fstream>

namespace tools3000::core {

namespace {

constexpr const wchar_t* kIfeoTaskMgrRegPath =
    L"SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion\\Image File Execution Options\\taskmgr.exe";

constexpr uint64_t kHistoryMinIntervalMs = 5000ULL;
constexpr uint64_t kHistoryRetentionMs = 7ULL * 24ULL * 3600ULL * 1000ULL;
constexpr size_t kHistoryCompactIntervalWrites = 120;

uint64_t currentEpochMs() {
    using namespace std::chrono;
    return static_cast<uint64_t>(
        duration_cast<milliseconds>(system_clock::now().time_since_epoch()).count());
}

std::filesystem::path getHistoryFilePath() {
    return WinUtils::getAppDataDirectory() / L"task_manager_history.jsonl";
}

std::string serviceStateToString(DWORD state) {
    switch (state) {
        case SERVICE_RUNNING: return "running";
        case SERVICE_STOPPED: return "stopped";
        case SERVICE_PAUSED: return "paused";
        case SERVICE_START_PENDING: return "starting";
        case SERVICE_STOP_PENDING: return "stopping";
        default: return "unknown";
    }
}

std::string serviceStartTypeToString(DWORD startType) {
    switch (startType) {
        case SERVICE_AUTO_START: return "auto";
        case SERVICE_DEMAND_START: return "manual";
        case SERVICE_DISABLED: return "disabled";
        default: return "unknown";
    }
}

bool parseServiceStartType(const std::string& text, DWORD& outType) {
    if (text == "auto") { outType = SERVICE_AUTO_START; return true; }
    if (text == "manual") { outType = SERVICE_DEMAND_START; return true; }
    if (text == "disabled") { outType = SERVICE_DISABLED; return true; }
    return false;
}

std::wstring formatWin32Error(const char* op, DWORD err) {
    (void)op;
    return std::to_wstring(err);
}

std::string makeAccessError(const char* op, DWORD err) {
    if (err == ERROR_ACCESS_DENIED || err == ERROR_ELEVATION_REQUIRED) {
        return "Administrator privileges required";
    }
    return std::string(op) + " failed (error " + std::to_string(err) + ")";
}

bool readStartupApprovedState(HKEY root, const wchar_t* subKey, const std::wstring& valueName) {
    HKEY hKey = nullptr;
    if (RegOpenKeyExW(root, subKey, 0, KEY_READ, &hKey) != ERROR_SUCCESS) {
        return true;
    }
    uint8_t buf[32] = {};
    DWORD size = sizeof(buf);
    DWORD type = 0;
    const LONG st = RegQueryValueExW(hKey, valueName.c_str(), nullptr, &type, buf, &size);
    RegCloseKey(hKey);
    if (st != ERROR_SUCCESS || type != REG_BINARY || size == 0) {
        return true;
    }
    return TaskManagerSystemOps::decodeStartupApprovedEnabled(buf, size);
}

bool writeStartupApprovedState(HKEY root, const wchar_t* subKey, const std::wstring& valueName,
                               bool enabled, std::string& outError) {
    HKEY hKey = nullptr;
    const LONG openSt = RegCreateKeyExW(
        root, subKey, 0, nullptr, 0, KEY_SET_VALUE, nullptr, &hKey, nullptr);
    if (openSt != ERROR_SUCCESS) {
        outError = makeAccessError("RegCreateKeyExW", static_cast<DWORD>(openSt));
        return false;
    }

    uint8_t payload[12] = {};
    payload[0] = enabled ? 0x02 : 0x03;
    if (!enabled) {
        FILETIME ft{};
        GetSystemTimeAsFileTime(&ft);
        memcpy(payload + 4, &ft, sizeof(ft));
    }

    const LONG setSt = RegSetValueExW(
        hKey, valueName.c_str(), 0, REG_BINARY, payload, sizeof(payload));
    RegCloseKey(hKey);
    if (setSt != ERROR_SUCCESS) {
        outError = makeAccessError("RegSetValueExW", static_cast<DWORD>(setSt));
        return false;
    }
    return true;
}

void enumerateRegistryRunKey(HKEY root, const wchar_t* runSubKey,
                             const wchar_t* approvedSubKey,
                             const std::string& locationId,
                             std::vector<TaskStartupItem>& out) {
    HKEY hKey = nullptr;
    if (RegOpenKeyExW(root, runSubKey, 0, KEY_READ, &hKey) != ERROR_SUCCESS) {
        return;
    }
    DWORD index = 0;
    wchar_t nameBuf[512] = {};
    wchar_t dataBuf[2048] = {};
    for (;;) {
        DWORD nameLen = static_cast<DWORD>(std::size(nameBuf));
        DWORD dataBytes = sizeof(dataBuf);
        DWORD type = 0;
        const LONG st = RegEnumValueW(
            hKey, index++, nameBuf, &nameLen, nullptr, &type,
            reinterpret_cast<LPBYTE>(dataBuf), &dataBytes);
        if (st == ERROR_NO_MORE_ITEMS) break;
        if (st != ERROR_SUCCESS) continue;
        if (type != REG_SZ && type != REG_EXPAND_SZ) continue;

        const std::wstring nameW(nameBuf, nameLen);
        size_t chars = dataBytes / sizeof(wchar_t);
        while (chars > 0 && dataBuf[chars - 1] == L'\0') --chars;
        const std::wstring cmdW(dataBuf, chars);

        TaskStartupItem item;
        item.name = WinUtils::wstringToUtf8(nameW);
        item.command = WinUtils::wstringToUtf8(cmdW);
        item.location = locationId;
        item.id = locationId + "|" + item.name;
        item.enabled = readStartupApprovedState(root, approvedSubKey, nameW);
        out.push_back(std::move(item));
    }
    RegCloseKey(hKey);
}

void enumerateStartupFolder(REFKNOWNFOLDERID folderId, HKEY approvedRoot,
                            const std::string& locationId,
                            std::vector<TaskStartupItem>& out) {
    PWSTR rawPath = nullptr;
    if (FAILED(SHGetKnownFolderPath(folderId, 0, nullptr, &rawPath)) || !rawPath) {
        return;
    }
    const std::filesystem::path dir(rawPath);
    CoTaskMemFree(rawPath);

    std::error_code ec;
    if (!std::filesystem::exists(dir, ec)) return;

    for (const auto& entry : std::filesystem::directory_iterator(dir, ec)) {
        if (!entry.is_regular_file(ec)) continue;
        const std::wstring fname = entry.path().filename().wstring();
        std::wstring lower = fname;
        std::transform(lower.begin(), lower.end(), lower.begin(), [](wchar_t c) {
            return static_cast<wchar_t>(std::towlower(c));
        });
        if (lower == L"desktop.ini") continue;

        TaskStartupItem item;
        item.name = WinUtils::wstringToUtf8(fname);
        item.command = WinUtils::wstringToUtf8(entry.path().wstring());
        item.location = locationId;
        item.id = locationId + "|" + item.name;
        item.enabled = readStartupApprovedState(
            approvedRoot,
            L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\StartupApproved\\StartupFolder",
            fname);
        out.push_back(std::move(item));
    }
}

bool parseStartupItemId(const std::string& itemId, std::string& outLocation, std::string& outName) {
    const size_t sep = itemId.find('|');
    if (sep == std::string::npos || sep == 0 || sep + 1 >= itemId.size()) {
        return false;
    }
    outLocation = itemId.substr(0, sep);
    outName = itemId.substr(sep + 1);
    return true;
}

}  // namespace

TaskManagerSystemOps& TaskManagerSystemOps::instance() {
    static TaskManagerSystemOps inst;
    return inst;
}

// ── Pure testable helpers ────────────────────────────────────────────────────

bool TaskManagerSystemOps::decodeStartupApprovedEnabled(const uint8_t* data, size_t len) noexcept {
    if (!data || len == 0) return true;
    // Windows Explorer StartupApproved convention: even first byte (0x02, 0x06) = enabled; odd (0x03, 0x07) = disabled.
    return (data[0] & 0x01u) == 0u;
}

std::vector<TaskHistoryPoint> TaskManagerSystemOps::downsampleHistoryPoints(
    const std::vector<TaskHistoryPoint>& raw, size_t maxPoints) {
    if (maxPoints == 0 || raw.size() <= maxPoints) {
        return raw;
    }
    std::vector<TaskHistoryPoint> out;
    out.reserve(maxPoints);
    const double bucketSize = static_cast<double>(raw.size()) / static_cast<double>(maxPoints);
    for (size_t b = 0; b < maxPoints; ++b) {
        const size_t start = static_cast<size_t>(b * bucketSize);
        const size_t end = std::min(raw.size(), static_cast<size_t>((b + 1) * bucketSize));
        if (start >= end) continue;
        // Preserve peak CPU sample in each bucket so spikes and their top processes are never smoothed away
        size_t bestIdx = start;
        for (size_t i = start + 1; i < end; ++i) {
            if (raw[i].cpuPct > raw[bestIdx].cpuPct) {
                bestIdx = i;
            }
        }
        out.push_back(raw[bestIdx]);
    }
    return out;
}

std::pair<std::wstring, std::wstring> TaskManagerSystemOps::splitCommandLineForShellExecute(
    std::wstring_view rawCmd) {
    while (!rawCmd.empty() && std::iswspace(rawCmd.front())) rawCmd.remove_prefix(1);
    while (!rawCmd.empty() && std::iswspace(rawCmd.back())) rawCmd.remove_suffix(1);
    if (rawCmd.empty()) return {{}, {}};

    if (rawCmd.front() == L'"') {
        const size_t closeQuote = rawCmd.find(L'"', 1);
        if (closeQuote != std::wstring_view::npos) {
            std::wstring exe(rawCmd.substr(1, closeQuote - 1));
            std::wstring_view rest = rawCmd.substr(closeQuote + 1);
            while (!rest.empty() && std::iswspace(rest.front())) rest.remove_prefix(1);
            return {std::move(exe), std::wstring(rest)};
        }
    }

    const size_t spacePos = rawCmd.find_first_of(L" \t");
    if (spacePos == std::wstring_view::npos) {
        return {std::wstring(rawCmd), {}};
    }
    std::wstring exe(rawCmd.substr(0, spacePos));
    std::wstring_view rest = rawCmd.substr(spacePos + 1);
    while (!rest.empty() && std::iswspace(rest.front())) rest.remove_prefix(1);
    return {std::move(exe), std::wstring(rest)};
}

// ── 1. Windows Services ──────────────────────────────────────────────────────

std::vector<TaskServiceEntry> TaskManagerSystemOps::collectServices() {
    std::vector<TaskServiceEntry> out;
    SC_HANDLE hScm = OpenSCManagerW(nullptr, nullptr, SC_MANAGER_ENUMERATE_SERVICE);
    if (!hScm) {
        return out;
    }

    DWORD bytesNeeded = 0;
    DWORD servicesReturned = 0;
    DWORD resumeHandle = 0;
    EnumServicesStatusExW(
        hScm, SC_ENUM_PROCESS_INFO, SERVICE_WIN32, SERVICE_STATE_ALL,
        nullptr, 0, &bytesNeeded, &servicesReturned, &resumeHandle, nullptr);

    if (bytesNeeded > 0) {
        std::vector<uint8_t> buf(bytesNeeded);
        if (EnumServicesStatusExW(
                hScm, SC_ENUM_PROCESS_INFO, SERVICE_WIN32, SERVICE_STATE_ALL,
                buf.data(), bytesNeeded, &bytesNeeded, &servicesReturned, &resumeHandle, nullptr)) {
            const auto* entries = reinterpret_cast<const ENUM_SERVICE_STATUS_PROCESSW*>(buf.data());
            out.reserve(servicesReturned);

            std::vector<uint8_t> cfgBuf(4096);
            for (DWORD i = 0; i < servicesReturned; ++i) {
                const auto& e = entries[i];
                TaskServiceEntry item;
                item.serviceName = WinUtils::wstringToUtf8(e.lpServiceName ? e.lpServiceName : L"");
                item.displayName = WinUtils::wstringToUtf8(e.lpDisplayName ? e.lpDisplayName : L"");
                item.status = serviceStateToString(e.ServiceStatusProcess.dwCurrentState);
                item.pid = e.ServiceStatusProcess.dwProcessId;
                item.startType = "unknown";

                SC_HANDLE hSvc = OpenServiceW(hScm, e.lpServiceName, SERVICE_QUERY_CONFIG);
                if (hSvc) {
                    DWORD needed = 0;
                    if (QueryServiceConfigW(
                            hSvc, reinterpret_cast<LPQUERY_SERVICE_CONFIGW>(cfgBuf.data()),
                            static_cast<DWORD>(cfgBuf.size()), &needed)) {
                        const auto* qsc = reinterpret_cast<const QUERY_SERVICE_CONFIGW*>(cfgBuf.data());
                        item.startType = serviceStartTypeToString(qsc->dwStartType);
                        if (qsc->lpBinaryPathName) {
                            item.binaryPath = WinUtils::wstringToUtf8(qsc->lpBinaryPathName);
                        }
                    }
                    CloseServiceHandle(hSvc);
                }
                out.push_back(std::move(item));
            }
        }
    }

    CloseServiceHandle(hScm);
    std::sort(out.begin(), out.end(), [](const TaskServiceEntry& a, const TaskServiceEntry& b) {
        return a.serviceName < b.serviceName;
    });
    return out;
}

nlohmann::json TaskManagerSystemOps::servicesToJson(const std::vector<TaskServiceEntry>& services) {
    nlohmann::json arr = nlohmann::json::array();
    for (const auto& s : services) {
        arr.push_back({
            {"serviceName", s.serviceName},
            {"displayName", s.displayName},
            {"status", s.status},
            {"startType", s.startType},
            {"pid", s.pid},
            {"binaryPath", s.binaryPath},
        });
    }
    return arr;
}

bool TaskManagerSystemOps::controlService(
    const std::string& serviceName, const std::string& action, std::string& outError) {
    if (serviceName.empty()) {
        outError = "Empty service name";
        return false;
    }
    const DWORD desiredAccess = (action == "start")
        ? SERVICE_START | SERVICE_QUERY_STATUS
        : (action == "stop")
            ? SERVICE_STOP | SERVICE_QUERY_STATUS
            : SERVICE_START | SERVICE_STOP | SERVICE_QUERY_STATUS;

    SC_HANDLE hScm = OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CONNECT);
    if (!hScm) {
        outError = makeAccessError("OpenSCManagerW", GetLastError());
        return false;
    }

    const std::wstring nameW = WinUtils::utf8ToWstring(serviceName);
    SC_HANDLE hSvc = OpenServiceW(hScm, nameW.c_str(), desiredAccess);
    if (!hSvc) {
        const DWORD err = GetLastError();
        CloseServiceHandle(hScm);
        outError = makeAccessError("OpenServiceW", err);
        return false;
    }

    auto doStop = [&]() -> bool {
        SERVICE_STATUS status{};
        if (!ControlService(hSvc, SERVICE_CONTROL_STOP, &status)) {
            const DWORD err = GetLastError();
            if (err != ERROR_SERVICE_NOT_ACTIVE) {
                outError = makeAccessError("ControlService(STOP)", err);
                return false;
            }
        }
        for (int i = 0; i < 30; ++i) {
            SERVICE_STATUS_PROCESS ssp{};
            DWORD bytes = 0;
            if (QueryServiceStatusEx(hSvc, SC_STATUS_PROCESS_INFO, reinterpret_cast<LPBYTE>(&ssp), sizeof(ssp), &bytes)) {
                if (ssp.dwCurrentState == SERVICE_STOPPED) break;
            }
            Sleep(100);
        }
        return true;
    };

    auto doStart = [&]() -> bool {
        if (!StartServiceW(hSvc, 0, nullptr)) {
            const DWORD err = GetLastError();
            if (err != ERROR_SERVICE_ALREADY_RUNNING) {
                outError = makeAccessError("StartServiceW", err);
                return false;
            }
        }
        return true;
    };

    bool ok = false;
    if (action == "start") {
        ok = doStart();
    } else if (action == "stop") {
        ok = doStop();
    } else if (action == "restart") {
        ok = doStop() && doStart();
    } else {
        outError = "Unsupported service action";
    }

    CloseServiceHandle(hSvc);
    CloseServiceHandle(hScm);
    return ok;
}

bool TaskManagerSystemOps::setServiceStartType(
    const std::string& serviceName, const std::string& startType, std::string& outError) {
    DWORD typeVal = SERVICE_NO_CHANGE;
    if (!parseServiceStartType(startType, typeVal)) {
        outError = "Invalid start type";
        return false;
    }
    SC_HANDLE hScm = OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CONNECT);
    if (!hScm) {
        outError = makeAccessError("OpenSCManagerW", GetLastError());
        return false;
    }
    const std::wstring nameW = WinUtils::utf8ToWstring(serviceName);
    SC_HANDLE hSvc = OpenServiceW(hScm, nameW.c_str(), SERVICE_CHANGE_CONFIG);
    if (!hSvc) {
        const DWORD err = GetLastError();
        CloseServiceHandle(hScm);
        outError = makeAccessError("OpenServiceW", err);
        return false;
    }
    const BOOL ok = ChangeServiceConfigW(
        hSvc, SERVICE_NO_CHANGE, typeVal, SERVICE_NO_CHANGE,
        nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr);
    const DWORD err = ok ? 0 : GetLastError();
    CloseServiceHandle(hSvc);
    CloseServiceHandle(hScm);
    if (!ok) {
        outError = makeAccessError("ChangeServiceConfigW", err);
        return false;
    }
    return true;
}

// ── 2. Startup Items ─────────────────────────────────────────────────────────

std::vector<TaskStartupItem> TaskManagerSystemOps::collectStartupItems() {
    std::vector<TaskStartupItem> out;
    enumerateRegistryRunKey(
        HKEY_CURRENT_USER,
        L"Software\\Microsoft\\Windows\\CurrentVersion\\Run",
        L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\StartupApproved\\Run",
        "hkcu_run", out);
    enumerateRegistryRunKey(
        HKEY_LOCAL_MACHINE,
        L"Software\\Microsoft\\Windows\\CurrentVersion\\Run",
        L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\StartupApproved\\Run",
        "hklm_run", out);
    enumerateRegistryRunKey(
        HKEY_LOCAL_MACHINE,
        L"Software\\WOW6432Node\\Microsoft\\Windows\\CurrentVersion\\Run",
        L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\StartupApproved\\Run32",
        "hklm_run32", out);
    enumerateStartupFolder(FOLDERID_Startup, HKEY_CURRENT_USER, "startup_user", out);
    enumerateStartupFolder(FOLDERID_CommonStartup, HKEY_LOCAL_MACHINE, "startup_common", out);

    std::sort(out.begin(), out.end(), [](const TaskStartupItem& a, const TaskStartupItem& b) {
        return a.name < b.name;
    });
    return out;
}

nlohmann::json TaskManagerSystemOps::startupItemsToJson(const std::vector<TaskStartupItem>& items) {
    nlohmann::json arr = nlohmann::json::array();
    for (const auto& it : items) {
        arr.push_back({
            {"id", it.id},
            {"name", it.name},
            {"command", it.command},
            {"location", it.location},
            {"enabled", it.enabled},
        });
    }
    return arr;
}

bool TaskManagerSystemOps::setStartupItemEnabled(
    const std::string& itemId, bool enabled, std::string& outError) {
    std::string loc, name;
    if (!parseStartupItemId(itemId, loc, name)) {
        outError = "Invalid startup item ID";
        return false;
    }
    const std::wstring nameW = WinUtils::utf8ToWstring(name);

    if (loc == "hkcu_run") {
        return writeStartupApprovedState(
            HKEY_CURRENT_USER,
            L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\StartupApproved\\Run",
            nameW, enabled, outError);
    }
    if (loc == "hklm_run") {
        return writeStartupApprovedState(
            HKEY_LOCAL_MACHINE,
            L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\StartupApproved\\Run",
            nameW, enabled, outError);
    }
    if (loc == "hklm_run32") {
        return writeStartupApprovedState(
            HKEY_LOCAL_MACHINE,
            L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\StartupApproved\\Run32",
            nameW, enabled, outError);
    }
    if (loc == "startup_user") {
        return writeStartupApprovedState(
            HKEY_CURRENT_USER,
            L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\StartupApproved\\StartupFolder",
            nameW, enabled, outError);
    }
    if (loc == "startup_common") {
        return writeStartupApprovedState(
            HKEY_LOCAL_MACHINE,
            L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\StartupApproved\\StartupFolder",
            nameW, enabled, outError);
    }
    outError = "Unknown startup location";
    return false;
}

bool TaskManagerSystemOps::deleteStartupItem(const std::string& itemId, std::string& outError) {
    std::string loc, name;
    if (!parseStartupItemId(itemId, loc, name)) {
        outError = "Invalid startup item ID";
        return false;
    }
    const std::wstring nameW = WinUtils::utf8ToWstring(name);

    auto deleteRegValue = [&](HKEY root, const wchar_t* subKey) -> bool {
        HKEY hKey = nullptr;
        const LONG st = RegOpenKeyExW(root, subKey, 0, KEY_SET_VALUE, &hKey);
        if (st != ERROR_SUCCESS) {
            outError = makeAccessError("RegOpenKeyExW", static_cast<DWORD>(st));
            return false;
        }
        const LONG delSt = RegDeleteValueW(hKey, nameW.c_str());
        RegCloseKey(hKey);
        if (delSt != ERROR_SUCCESS) {
            outError = makeAccessError("RegDeleteValueW", static_cast<DWORD>(delSt));
            return false;
        }
        return true;
    };

    if (loc == "hkcu_run") {
        return deleteRegValue(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Run");
    }
    if (loc == "hklm_run") {
        return deleteRegValue(HKEY_LOCAL_MACHINE, L"Software\\Microsoft\\Windows\\CurrentVersion\\Run");
    }
    if (loc == "hklm_run32") {
        return deleteRegValue(HKEY_LOCAL_MACHINE, L"Software\\WOW6432Node\\Microsoft\\Windows\\CurrentVersion\\Run");
    }
    if (loc == "startup_user" || loc == "startup_common") {
        PWSTR rawPath = nullptr;
        const HRESULT hr = SHGetKnownFolderPath(
            loc == "startup_user" ? FOLDERID_Startup : FOLDERID_CommonStartup,
            0, nullptr, &rawPath);
        if (FAILED(hr) || !rawPath) {
            outError = "Failed to resolve startup folder";
            return false;
        }
        const std::filesystem::path target = std::filesystem::path(rawPath) / nameW;
        CoTaskMemFree(rawPath);
        std::error_code ec;
        if (!std::filesystem::remove(target, ec)) {
            outError = ec ? ec.message() : "Failed to delete startup file";
            return false;
        }
        return true;
    }
    outError = "Unknown startup location";
    return false;
}

// ── 3. Performance History Timeline ──────────────────────────────────────────

void TaskManagerSystemOps::recordHistorySample(const TaskSnapshotResult& snapshot) {
    const uint64_t nowMs = currentEpochMs();
    std::lock_guard<std::mutex> lock(m_historyMutex);
    if (m_lastRecordedEpochMs > 0 && nowMs >= m_lastRecordedEpochMs &&
        (nowMs - m_lastRecordedEpochMs) < kHistoryMinIntervalMs) {
        return;
    }
    m_lastRecordedEpochMs = nowMs;

    // Pick Top 5 busiest processes by CPU (tie-break by memory)
    std::vector<const TaskProcessEntry*> sorted;
    sorted.reserve(snapshot.processes.size());
    for (const auto& p : snapshot.processes) {
        sorted.push_back(&p);
    }
    const size_t topN = std::min<size_t>(5, sorted.size());
    std::partial_sort(
        sorted.begin(), sorted.begin() + static_cast<ptrdiff_t>(topN), sorted.end(),
        [](const TaskProcessEntry* a, const TaskProcessEntry* b) {
            if (a->cpuPercent != b->cpuPercent) return a->cpuPercent > b->cpuPercent;
            return a->workingSetBytes > b->workingSetBytes;
        });

    nlohmann::json topArr = nlohmann::json::array();
    for (size_t i = 0; i < topN; ++i) {
        topArr.push_back({
            {"pid", sorted[i]->pid},
            {"name", sorted[i]->displayName},
            {"cpuPct", sorted[i]->cpuPercent},
            {"memBytes", sorted[i]->workingSetBytes},
        });
    }

    const auto& perf = snapshot.performance;
    nlohmann::json rec = {
        {"ts", nowMs},
        {"cpu", perf.cpuUsagePct},
        {"mem", perf.memUsagePct},
        {"dr", perf.diskReadBytesPerSec},
        {"dw", perf.diskWriteBytesPerSec},
        {"nr", perf.netRecvBytesPerSec},
        {"ns", perf.netSendBytesPerSec},
        {"gpu", perf.gpuUsagePct},
        {"top", std::move(topArr)},
    };

    const auto filePath = getHistoryFilePath();
    std::error_code ec;
    std::filesystem::create_directories(filePath.parent_path(), ec);
    {
        std::ofstream ofs(filePath, std::ios::app | std::ios::binary);
        if (ofs) {
            ofs << rec.dump() << '\n';
        }
    }

    // Periodic retention compaction (keep last 7 days)
    if (++m_writesSinceCompact >= kHistoryCompactIntervalWrites) {
        m_writesSinceCompact = 0;
        const uint64_t cutoff = nowMs > kHistoryRetentionMs ? (nowMs - kHistoryRetentionMs) : 0;
        std::vector<std::string> kept;
        {
            std::ifstream ifs(filePath, std::ios::binary);
            std::string line;
            while (std::getline(ifs, line)) {
                if (line.empty()) continue;
                try {
                    auto parsed = nlohmann::json::parse(line);
                    if (parsed.value("ts", 0ULL) >= cutoff) {
                        kept.push_back(std::move(line));
                    }
                } catch (...) {
                }
            }
        }
        const auto tmpPath = filePath.wstring() + L".tmp";
        {
            std::ofstream ofs(tmpPath, std::ios::trunc | std::ios::binary);
            for (const auto& l : kept) {
                ofs << l << '\n';
            }
        }
        std::filesystem::rename(tmpPath, filePath, ec);
    }
}

std::vector<TaskHistoryPoint> TaskManagerSystemOps::queryHistory(int rangeMinutes, int maxPoints) {
    const uint64_t nowMs = currentEpochMs();
    const uint64_t spanMs = static_cast<uint64_t>(std::max(1, rangeMinutes)) * 60ULL * 1000ULL;
    const uint64_t cutoffMs = nowMs > spanMs ? (nowMs - spanMs) : 0;

    std::vector<TaskHistoryPoint> raw;
    {
        std::lock_guard<std::mutex> lock(m_historyMutex);
        std::ifstream ifs(getHistoryFilePath(), std::ios::binary);
        std::string line;
        while (std::getline(ifs, line)) {
            if (line.empty()) continue;
            try {
                const auto j = nlohmann::json::parse(line);
                const uint64_t ts = j.value("ts", 0ULL);
                if (ts < cutoffMs) continue;

                TaskHistoryPoint pt;
                pt.epochMs = ts;
                pt.cpuPct = j.value("cpu", 0.0);
                pt.memPct = j.value("mem", 0.0);
                pt.diskReadBps = j.value("dr", 0ULL);
                pt.diskWriteBps = j.value("dw", 0ULL);
                pt.netRecvBps = j.value("nr", 0ULL);
                pt.netSendBps = j.value("ns", 0ULL);
                pt.gpuPct = j.value("gpu", 0.0);
                if (j.contains("top") && j["top"].is_array()) {
                    for (const auto& tp : j["top"]) {
                        TaskHistoryTopProc p;
                        p.pid = tp.value("pid", 0u);
                        p.name = tp.value("name", std::string{});
                        p.cpuPct = tp.value("cpuPct", 0.0);
                        p.memBytes = tp.value("memBytes", 0ULL);
                        pt.topProcs.push_back(std::move(p));
                    }
                }
                raw.push_back(std::move(pt));
            } catch (...) {
            }
        }
    }

    return downsampleHistoryPoints(raw, static_cast<size_t>(std::clamp(maxPoints, 16, 480)));
}

nlohmann::json TaskManagerSystemOps::historyToJson(const std::vector<TaskHistoryPoint>& points) {
    nlohmann::json arr = nlohmann::json::array();
    for (const auto& pt : points) {
        nlohmann::json top = nlohmann::json::array();
        for (const auto& tp : pt.topProcs) {
            top.push_back({
                {"pid", tp.pid},
                {"name", tp.name},
                {"cpuPct", tp.cpuPct},
                {"memBytes", tp.memBytes},
            });
        }
        arr.push_back({
            {"epochMs", pt.epochMs},
            {"cpuPct", pt.cpuPct},
            {"memPct", pt.memPct},
            {"diskReadBps", pt.diskReadBps},
            {"diskWriteBps", pt.diskWriteBps},
            {"netRecvBps", pt.netRecvBps},
            {"netSendBps", pt.netSendBps},
            {"gpuPct", pt.gpuPct},
            {"topProcs", std::move(top)},
        });
    }
    return arr;
}

bool TaskManagerSystemOps::clearHistory() {
    std::lock_guard<std::mutex> lock(m_historyMutex);
    std::error_code ec;
    std::filesystem::remove(getHistoryFilePath(), ec);
    m_lastRecordedEpochMs = 0;
    return !ec;
}

// ── 4. System Integration (IFEO Taskmgr Replacement & Run New Task) ──────────

bool TaskManagerSystemOps::isSystemTaskManagerReplaced() {
    HKEY hKey = nullptr;
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, kIfeoTaskMgrRegPath, 0, KEY_READ, &hKey) != ERROR_SUCCESS) {
        return false;
    }
    wchar_t buf[1024] = {};
    DWORD bytes = sizeof(buf);
    DWORD type = 0;
    const LONG st = RegQueryValueExW(hKey, L"Debugger", nullptr, &type, reinterpret_cast<LPBYTE>(buf), &bytes);
    RegCloseKey(hKey);
    if (st != ERROR_SUCCESS || (type != REG_SZ && type != REG_EXPAND_SZ)) {
        return false;
    }
    std::wstring val(buf);
    std::transform(val.begin(), val.end(), val.begin(), [](wchar_t c) {
        return static_cast<wchar_t>(std::towlower(c));
    });
    return (val.find(L"tools3000.exe") != std::wstring::npos ||
            val.find(L"fuyukit.exe") != std::wstring::npos) &&
           val.find(L"--task-manager") != std::wstring::npos;
}

bool TaskManagerSystemOps::setReplaceSystemTaskManager(bool enabled, std::string& outError) {
    HKEY hKey = nullptr;
    if (enabled) {
        const LONG st = RegCreateKeyExW(
            HKEY_LOCAL_MACHINE, kIfeoTaskMgrRegPath, 0, nullptr, 0,
            KEY_SET_VALUE, nullptr, &hKey, nullptr);
        if (st != ERROR_SUCCESS) {
            outError = makeAccessError("RegCreateKeyExW(IFEO)", static_cast<DWORD>(st));
            return false;
        }
        const std::wstring exePath = WinUtils::getExePath().wstring();
        const std::wstring debuggerCmd = L"\"" + exePath + L"\" --task-manager";
        const DWORD byteLen = static_cast<DWORD>((debuggerCmd.size() + 1) * sizeof(wchar_t));
        const LONG setSt = RegSetValueExW(
            hKey, L"Debugger", 0, REG_SZ,
            reinterpret_cast<const BYTE*>(debuggerCmd.c_str()), byteLen);
        RegCloseKey(hKey);
        if (setSt != ERROR_SUCCESS) {
            outError = makeAccessError("RegSetValueExW(IFEO)", static_cast<DWORD>(setSt));
            return false;
        }
        return true;
    } else {
        const LONG st = RegOpenKeyExW(
            HKEY_LOCAL_MACHINE, kIfeoTaskMgrRegPath, 0, KEY_SET_VALUE, &hKey);
        if (st == ERROR_FILE_NOT_FOUND) {
            return true;
        }
        if (st != ERROR_SUCCESS) {
            outError = makeAccessError("RegOpenKeyExW(IFEO)", static_cast<DWORD>(st));
            return false;
        }
        const LONG delSt = RegDeleteValueW(hKey, L"Debugger");
        RegCloseKey(hKey);
        if (delSt != ERROR_SUCCESS && delSt != ERROR_FILE_NOT_FOUND) {
            outError = makeAccessError("RegDeleteValueW(IFEO)", static_cast<DWORD>(delSt));
            return false;
        }
        return true;
    }
}

bool TaskManagerSystemOps::runNewTask(
    const std::string& commandLine, bool runAsAdmin, std::string& outError) {
    const std::wstring cmdW = WinUtils::utf8ToWstring(commandLine);
    const auto [file, params] = splitCommandLineForShellExecute(cmdW);
    if (file.empty()) {
        outError = "Command cannot be empty";
        return false;
    }

    SHELLEXECUTEINFOW sei{};
    sei.cbSize = sizeof(sei);
    sei.fMask = SEE_MASK_NOASYNC | SEE_MASK_FLAG_NO_UI;
    sei.lpVerb = runAsAdmin ? L"runas" : L"open";
    sei.lpFile = file.c_str();
    sei.lpParameters = params.empty() ? nullptr : params.c_str();
    sei.nShow = SW_SHOWNORMAL;

    if (!ShellExecuteExW(&sei)) {
        outError = makeAccessError("ShellExecuteExW", GetLastError());
        return false;
    }
    return true;
}

}  // namespace tools3000::core
