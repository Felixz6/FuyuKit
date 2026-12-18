// ─────────────────────────────────────────────────────────────────────────────
// TaskManagerEngine.cpp — 原生 C++20 任务管理器与系统性能遥测引擎实现
// ─────────────────────────────────────────────────────────────────────────────

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#include <iphlpapi.h>

#include "core/taskmanager/TaskManagerEngine.h"
#include "core/taskmanager/TaskManagerSystemOps.h"

#include "core/logger/Logger.h"
#include "core/utils/FileLocksmithEngine.h"
#include "core/utils/WinUtils.h"

#include <dxgi1_4.h>
#include <powrprof.h>
#include <psapi.h>
#include <shellapi.h>
#include <winioctl.h>
#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cwctype>
#include <queue>
#include <unordered_set>

namespace tools3000::core {

namespace {

using Microsoft::WRL::ComPtr;

// ── Native NT structures (stable across Windows 10/11 x64 & ARM64) ───────────

using NtStatus = LONG;
constexpr NtStatus kStatusSuccess = 0x00000000L;
constexpr NtStatus kStatusInfoLengthMismatch = static_cast<NtStatus>(0xC0000004L);

struct T3kUnicodeString {
    USHORT Length;
    USHORT MaximumLength;
    PWSTR Buffer;
};

struct T3kSystemProcessInformation {
    ULONG NextEntryOffset;
    ULONG NumberOfThreads;
    LARGE_INTEGER WorkingSetPrivateSize;
    ULONG HardFaultCount;
    ULONG NumberOfThreadsHighWatermark;
    ULONGLONG CycleTime;
    LARGE_INTEGER CreateTime;
    LARGE_INTEGER UserTime;
    LARGE_INTEGER KernelTime;
    T3kUnicodeString ImageName;
    LONG BasePriority;
    HANDLE UniqueProcessId;
    HANDLE InheritedFromUniqueProcessId;
    ULONG HandleCount;
    ULONG SessionId;
    ULONG_PTR UniqueProcessKey;
    SIZE_T PeakVirtualSize;
    SIZE_T VirtualSize;
    ULONG PageFaultCount;
    SIZE_T PeakWorkingSetSize;
    SIZE_T WorkingSetSize;
    SIZE_T QuotaPeakPagedPoolUsage;
    SIZE_T QuotaPagedPoolUsage;
    SIZE_T QuotaPeakNonPagedPoolUsage;
    SIZE_T QuotaNonPagedPoolUsage;
    SIZE_T PagefileUsage;
    SIZE_T PeakPagefileUsage;
    SIZE_T PrivatePageCount;
    LARGE_INTEGER ReadOperationCount;
    LARGE_INTEGER WriteOperationCount;
    LARGE_INTEGER OtherOperationCount;
    LARGE_INTEGER ReadTransferCount;
    LARGE_INTEGER WriteTransferCount;
    LARGE_INTEGER OtherTransferCount;
};

struct T3kSystemProcessorPerfInfo {
    LARGE_INTEGER IdleTime;
    LARGE_INTEGER KernelTime;
    LARGE_INTEGER UserTime;
    LARGE_INTEGER DpcTime;
    LARGE_INTEGER InterruptTime;
    ULONG InterruptCount;
    ULONG Reserved;
};

struct T3kProcessorPowerInfo {
    ULONG Number;
    ULONG MaxMhz;
    ULONG CurrentMhz;
    ULONG MhzLimit;
    ULONG MaxIdleState;
    ULONG CurrentIdleState;
};

using NtQuerySystemInformationFn = NtStatus(NTAPI*)(
    ULONG SystemInformationClass,
    PVOID SystemInformation,
    ULONG SystemInformationLength,
    PULONG ReturnLength);

constexpr ULONG kSystemProcessInformationClass = 5;
constexpr ULONG kSystemProcessorPerformanceInformationClass = 8;

NtQuerySystemInformationFn resolveNtQuerySystemInformation() {
    static NtQuerySystemInformationFn fn = []() -> NtQuerySystemInformationFn {
        HMODULE ntdll = GetModuleHandleW(L"ntdll.dll");
        if (!ntdll) return nullptr;
        return reinterpret_cast<NtQuerySystemInformationFn>(
            GetProcAddress(ntdll, "NtQuerySystemInformation"));
    }();
    return fn;
}

// ── Dynamic PDH declarations for GPU Engine utilization ──────────────────────

constexpr DWORD kPdhFmtDouble = 0x00000200;
constexpr LONG kPdhMoreData = static_cast<LONG>(0x800007D2L);

struct T3kPdhFmtCounterValue {
    DWORD CStatus;
    union {
        LONG longValue;
        double doubleValue;
        LONGLONG largeValue;
        LPCSTR AnsiStringValue;
        LPCWSTR WideStringValue;
    };
};

struct T3kPdhFmtCounterValueItemW {
    LPWSTR szName;
    T3kPdhFmtCounterValue FmtValue;
};

using PdhOpenQueryWFn = LONG(WINAPI*)(LPCWSTR, DWORD_PTR, void**);
using PdhAddEnglishCounterWFn = LONG(WINAPI*)(void*, LPCWSTR, DWORD_PTR, void**);
using PdhCollectQueryDataFn = LONG(WINAPI*)(void*);
using PdhGetFormattedCounterValueFn = LONG(WINAPI*)(void*, DWORD, DWORD*, T3kPdhFmtCounterValue*);
using PdhGetFormattedCounterArrayWFn = LONG(WINAPI*)(void*, DWORD, DWORD*, DWORD*, T3kPdhFmtCounterValueItemW*);
using PdhCloseQueryFn = LONG(WINAPI*)(void*);

// ── Dynamic NVIDIA NVML declarations (zero extra kernel driver) ──────────────
using NvmlReturn = int;
constexpr NvmlReturn kNvmlSuccess = 0;
constexpr unsigned int kNvmlTempGpu = 0;

using NvmlInitV2Fn = NvmlReturn(*)();
using NvmlShutdownFn = NvmlReturn(*)();
using NvmlDeviceGetHandleByIndexV2Fn = NvmlReturn(*)(unsigned int, void**);
using NvmlDeviceGetTemperatureFn = NvmlReturn(*)(void*, unsigned int, unsigned int*);
using NvmlDeviceGetPowerUsageFn = NvmlReturn(*)(void*, unsigned int*);
using NvmlDeviceGetFanSpeedFn = NvmlReturn(*)(void*, unsigned int*);

// ── String & formatting helpers ──────────────────────────────────────────────

std::string wideToUtf8(std::wstring_view wide) {
    if (wide.empty()) return {};
    const int needed = WideCharToMultiByte(
        CP_UTF8, 0, wide.data(), static_cast<int>(wide.size()),
        nullptr, 0, nullptr, nullptr);
    if (needed <= 0) return {};
    std::string out(static_cast<size_t>(needed), '\0');
    WideCharToMultiByte(
        CP_UTF8, 0, wide.data(), static_cast<int>(wide.size()),
        out.data(), needed, nullptr, nullptr);
    return out;
}

std::wstring utf8ToWide(std::string_view utf8) {
    if (utf8.empty()) return {};
    const int needed = MultiByteToWideChar(
        CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()),
        nullptr, 0);
    if (needed <= 0) return {};
    std::wstring out(static_cast<size_t>(needed), L'\0');
    MultiByteToWideChar(
        CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()),
        out.data(), needed);
    return out;
}

std::wstring toLowerW(std::wstring_view sv) {
    std::wstring out(sv);
    std::transform(out.begin(), out.end(), out.begin(), [](wchar_t ch) {
        return static_cast<wchar_t>(std::towlower(ch));
    });
    return out;
}

std::string trimAscii(std::string s) {
    auto isSpace = [](unsigned char c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n'; };
    while (!s.empty() && isSpace(static_cast<unsigned char>(s.front()))) s.erase(s.begin());
    while (!s.empty() && isSpace(static_cast<unsigned char>(s.back()))) s.pop_back();
    return s;
}

std::string riskToString(LockProcessRisk risk) {
    switch (risk) {
        case LockProcessRisk::Explorer:
            return "explorer";
        case LockProcessRisk::CriticalSystem:
            return "critical";
        default:
            return "normal";
    }
}

std::string priorityClassToString(DWORD prio) {
    switch (prio) {
        case REALTIME_PRIORITY_CLASS:
            return "realtime";
        case HIGH_PRIORITY_CLASS:
            return "high";
        case ABOVE_NORMAL_PRIORITY_CLASS:
            return "above_normal";
        case NORMAL_PRIORITY_CLASS:
            return "normal";
        case BELOW_NORMAL_PRIORITY_CLASS:
            return "below_normal";
        case IDLE_PRIORITY_CLASS:
            return "idle";
        default:
            return "unknown";
    }
}

bool parsePriorityClass(const std::string& name, DWORD& outClass) {
    if (name == "realtime") { outClass = REALTIME_PRIORITY_CLASS; return true; }
    if (name == "high") { outClass = HIGH_PRIORITY_CLASS; return true; }
    if (name == "above_normal") { outClass = ABOVE_NORMAL_PRIORITY_CLASS; return true; }
    if (name == "normal") { outClass = NORMAL_PRIORITY_CLASS; return true; }
    if (name == "below_normal") { outClass = BELOW_NORMAL_PRIORITY_CLASS; return true; }
    if (name == "idle") { outClass = IDLE_PRIORITY_CLASS; return true; }
    return false;
}

std::string stripExeExtension(const std::string& name) {
    if (name.size() > 4) {
        std::string tail = name.substr(name.size() - 4);
        std::transform(tail.begin(), tail.end(), tail.begin(), [](unsigned char c) {
            return static_cast<char>(std::tolower(c));
        });
        if (tail == ".exe") {
            return name.substr(0, name.size() - 4);
        }
    }
    return name;
}

std::unordered_map<uint32_t, std::string> collectVisibleWindowTitles() {
    std::unordered_map<uint32_t, std::string> map;
    EnumWindows([](HWND hwnd, LPARAM lParam) -> BOOL {
        if (!IsWindowVisible(hwnd)) return TRUE;
        if (GetWindow(hwnd, GW_OWNER) != nullptr) return TRUE;
        const LONG_PTR exStyle = GetWindowLongPtrW(hwnd, GWL_EXSTYLE);
        if ((exStyle & WS_EX_TOOLWINDOW) != 0) return TRUE;

        const int len = GetWindowTextLengthW(hwnd);
        if (len <= 0) return TRUE;

        DWORD pid = 0;
        GetWindowThreadProcessId(hwnd, &pid);
        if (pid == 0) return TRUE;

        auto* outMap = reinterpret_cast<std::unordered_map<uint32_t, std::string>*>(lParam);
        if (outMap->find(pid) != outMap->end()) return TRUE;

        std::wstring title(static_cast<size_t>(len) + 1, L'\0');
        const int copied = GetWindowTextW(hwnd, title.data(), len + 1);
        if (copied > 0) {
            title.resize(static_cast<size_t>(copied));
            (*outMap)[pid] = wideToUtf8(title);
        }
        return TRUE;
    }, reinterpret_cast<LPARAM>(&map));
    return map;
}

std::string formatIpv4(DWORD networkOrderAddr) {
    IN_ADDR addr{};
    addr.S_un.S_addr = networkOrderAddr;
    wchar_t buf[INET_ADDRSTRLEN] = {};
    if (InetNtopW(AF_INET, &addr, buf, INET_ADDRSTRLEN)) {
        return wideToUtf8(buf);
    }
    return "0.0.0.0";
}

std::string formatIpv6(const UCHAR rawAddr[16]) {
    IN6_ADDR addr{};
    memcpy(&addr, rawAddr, 16);
    wchar_t buf[INET6_ADDRSTRLEN] = {};
    if (InetNtopW(AF_INET6, &addr, buf, INET6_ADDRSTRLEN)) {
        return wideToUtf8(buf);
    }
    return "::";
}

std::vector<uint8_t> querySystemProcessBuffer() {
    auto fn = resolveNtQuerySystemInformation();
    if (!fn) return {};

    ULONG bufSize = 512 * 1024;
    std::vector<uint8_t> buffer;
    for (int attempt = 0; attempt < 6; ++attempt) {
        buffer.resize(bufSize);
        ULONG retLen = 0;
        const NtStatus st = fn(kSystemProcessInformationClass, buffer.data(), bufSize, &retLen);
        if (st == kStatusSuccess) {
            return buffer;
        }
        if (st == kStatusInfoLengthMismatch) {
            bufSize = (retLen > bufSize) ? (retLen + 64 * 1024) : (bufSize * 2);
            continue;
        }
        return {};
    }
    return {};
}

}  // namespace

// ── Singleton & lifecycle ────────────────────────────────────────────────────

TaskManagerEngine& TaskManagerEngine::instance() {
    static TaskManagerEngine inst;
    return inst;
}

TaskManagerEngine::TaskManagerEngine() = default;

TaskManagerEngine::~TaskManagerEngine() {
    std::lock_guard<std::mutex> lock(m_mutex);
    if (m_pdhModule && m_pdhQuery) {
        auto closeFn = reinterpret_cast<PdhCloseQueryFn>(GetProcAddress(m_pdhModule, "PdhCloseQuery"));
        if (closeFn) {
            closeFn(m_pdhQuery);
        }
        m_pdhQuery = nullptr;
        m_pdhGpuCounter = nullptr;
        m_pdhCpuPerfCounter = nullptr;
    }
    if (m_pdhModule) {
        FreeLibrary(m_pdhModule);
        m_pdhModule = nullptr;
    }
    if (m_nvmlModule) {
        if (m_nvmlInitialized) {
            auto shutFn = reinterpret_cast<NvmlShutdownFn>(GetProcAddress(m_nvmlModule, "nvmlShutdown"));
            if (shutFn) shutFn();
            m_nvmlInitialized = false;
        }
        m_nvmlDevice = nullptr;
        FreeLibrary(m_nvmlModule);
        m_nvmlModule = nullptr;
    }
}

void TaskManagerEngine::resetCaches() {
    std::lock_guard<std::mutex> lock(m_mutex);
    m_prevSnapshotTickMs = 0;
    m_prevProcSamples.clear();
    m_pathCache.clear();
    m_prevCoreSamples.clear();
    m_prevDiskSamples.clear();
    m_prevNetSamples.clear();
}

// ── Pure testable algorithms ─────────────────────────────────────────────────

double TaskManagerEngine::computeCpuPercent(uint64_t deltaKernel100ns,
                                            uint64_t deltaUser100ns,
                                            uint64_t deltaWall100ns,
                                            uint32_t logicalCores) noexcept {
    if (deltaWall100ns == 0 || logicalCores == 0) return 0.0;
    const double totalProc = static_cast<double>(deltaKernel100ns + deltaUser100ns);
    const double denom = static_cast<double>(deltaWall100ns) * static_cast<double>(logicalCores);
    if (denom <= 0.0) return 0.0;
    const double pct = (totalProc / denom) * 100.0;
    return std::clamp(pct, 0.0, 100.0);
}

double TaskManagerEngine::computeCoreUtilization(uint64_t deltaIdle100ns,
                                                 uint64_t deltaKernel100ns,
                                                 uint64_t deltaUser100ns) noexcept {
    // Note: Windows KernelTime includes IdleTime.
    const uint64_t totalTime = deltaKernel100ns + deltaUser100ns;
    if (totalTime == 0 || deltaIdle100ns >= totalTime) return 0.0;
    const uint64_t busyTime = totalTime - deltaIdle100ns;
    const double pct = (static_cast<double>(busyTime) / static_cast<double>(totalTime)) * 100.0;
    return std::clamp(pct, 0.0, 100.0);
}

std::string TaskManagerEngine::classifyProcessCategory(uint32_t pid,
                                                       bool hasVisibleWindow,
                                                       std::wstring_view exeName,
                                                       std::wstring_view exePath,
                                                       std::wstring_view windowsDir) {
    if (pid == 0 || pid == 4) return "windows";
    const std::wstring lowerName = toLowerW(exeName);
    if (lowerName == L"system" || lowerName == L"system idle process" ||
        lowerName == L"idle" || lowerName == L"registry" ||
        lowerName == L"memcompression" || lowerName == L"secure system") {
        return "windows";
    }
    if (hasVisibleWindow && lowerName != L"explorer.exe" &&
        lowerName != L"applicationframehost.exe" && lowerName != L"shellexperiencehost.exe" &&
        lowerName != L"startmenuexperiencehost.exe" && lowerName != L"textinputhost.exe") {
        return "app";
    }

    static const std::unordered_set<std::wstring> kWindowsNames = {
        L"svchost.exe", L"csrss.exe", L"smss.exe", L"wininit.exe", L"winlogon.exe",
        L"lsass.exe", L"services.exe", L"dwm.exe", L"explorer.exe", L"fontdrvhost.exe",
        L"audiodg.exe", L"spoolsv.exe", L"conhost.exe", L"ctfmon.exe", L"dllhost.exe",
        L"sihost.exe", L"taskhostw.exe", L"runtimebroker.exe", L"searchindexer.exe",
        L"searchhost.exe", L"shellexperiencehost.exe", L"startmenuexperiencehost.exe",
        L"wmiprvse.exe", L"lsaiso.exe", L"dashost.exe", L"msmpeng.exe", L"nissrv.exe",
        L"securityhealthservice.exe", L"tiworker.exe", L"trustedinstaller.exe",
        L"wuauclt.exe", L"applicationframehost.exe", L"textinputhost.exe",
        L"backgroundtaskhost.exe", L"systemsettings.exe", L"smartscreen.exe",
    };
    if (kWindowsNames.count(lowerName) > 0) {
        return "windows";
    }

    if (!windowsDir.empty() && !exePath.empty()) {
        const std::wstring lowerPath = toLowerW(exePath);
        const std::wstring lowerWin = toLowerW(windowsDir);
        const std::wstring sys32 = lowerWin + L"\\system32\\";
        const std::wstring syswow = lowerWin + L"\\syswow64\\";
        if (lowerPath.rfind(sys32, 0) == 0 || lowerPath.rfind(syswow, 0) == 0) {
            return "windows";
        }
    }

    return "background";
}

std::string TaskManagerEngine::tcpStateToString(uint32_t state) {
    switch (state) {
        case MIB_TCP_STATE_CLOSED: return "CLOSED";
        case MIB_TCP_STATE_LISTEN: return "LISTEN";
        case MIB_TCP_STATE_SYN_SENT: return "SYN_SENT";
        case MIB_TCP_STATE_SYN_RCVD: return "SYN_RCVD";
        case MIB_TCP_STATE_ESTAB: return "ESTABLISHED";
        case MIB_TCP_STATE_FIN_WAIT1: return "FIN_WAIT1";
        case MIB_TCP_STATE_FIN_WAIT2: return "FIN_WAIT2";
        case MIB_TCP_STATE_CLOSE_WAIT: return "CLOSE_WAIT";
        case MIB_TCP_STATE_CLOSING: return "CLOSING";
        case MIB_TCP_STATE_LAST_ACK: return "LAST_ACK";
        case MIB_TCP_STATE_TIME_WAIT: return "TIME_WAIT";
        case MIB_TCP_STATE_DELETE_TCB: return "DELETE_TCB";
        default: return "UNKNOWN";
    }
}

std::vector<uint32_t> TaskManagerEngine::collectDescendantPids(
    const std::vector<std::pair<uint32_t, uint32_t>>& pidParentPairs,
    const std::vector<uint32_t>& rootPids) {
    std::unordered_map<uint32_t, std::vector<uint32_t>> childrenMap;
    for (const auto& [pid, ppid] : pidParentPairs) {
        if (pid == 0 || pid == ppid) continue;
        childrenMap[ppid].push_back(pid);
    }

    std::unordered_set<uint32_t> visited;
    std::vector<uint32_t> bfsOrder;
    std::queue<uint32_t> q;

    for (uint32_t root : rootPids) {
        if (root == 0) continue;
        if (visited.insert(root).second) {
            q.push(root);
            bfsOrder.push_back(root);
        }
    }

    while (!q.empty()) {
        const uint32_t cur = q.front();
        q.pop();
        auto it = childrenMap.find(cur);
        if (it == childrenMap.end()) continue;
        for (uint32_t child : it->second) {
            if (visited.insert(child).second) {
                q.push(child);
                bfsOrder.push_back(child);
            }
        }
    }

    // Reverse BFS order so children are terminated before parents.
    std::reverse(bfsOrder.begin(), bfsOrder.end());
    return bfsOrder;
}

// ── Static hardware metadata ─────────────────────────────────────────────────

void TaskManagerEngine::ensureStaticHardwareInfoLocked() {
    if (m_staticInfoInitialized) return;
    m_staticInfoInitialized = true;

    // Windows directory
    wchar_t winDirBuf[MAX_PATH] = {};
    if (GetWindowsDirectoryW(winDirBuf, MAX_PATH) > 0) {
        m_windowsDirLower = toLowerW(winDirBuf);
    }

    // CPU Name from registry
    HKEY hKey = nullptr;
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE,
                      L"HARDWARE\\DESCRIPTION\\System\\CentralProcessor\\0",
                      0, KEY_READ, &hKey) == ERROR_SUCCESS) {
        wchar_t nameBuf[256] = {};
        DWORD bufBytes = sizeof(nameBuf);
        if (RegQueryValueExW(hKey, L"ProcessorNameString", nullptr, nullptr,
                             reinterpret_cast<LPBYTE>(nameBuf), &bufBytes) == ERROR_SUCCESS) {
            m_cpuName = trimAscii(wideToUtf8(nameBuf));
        }
        DWORD mhz = 0;
        DWORD mhzBytes = sizeof(mhz);
        if (RegQueryValueExW(hKey, L"~MHz", nullptr, nullptr,
                             reinterpret_cast<LPBYTE>(&mhz), &mhzBytes) == ERROR_SUCCESS) {
            m_baseMhz = mhz;
        }
        RegCloseKey(hKey);
    }
    if (m_cpuName.empty()) {
        m_cpuName = "CPU";
    }

    // Logical & Physical core count + sockets + L1/L2/L3 cache + virtualization
    const DWORD activeLogical = GetActiveProcessorCount(ALL_PROCESSOR_GROUPS);
    m_logicalCores = activeLogical > 0 ? activeLogical : 1;
    m_virtualizationEnabled = (IsProcessorFeaturePresent(PF_VIRT_FIRMWARE_ENABLED) != FALSE);

    DWORD len = 0;
    GetLogicalProcessorInformationEx(RelationAll, nullptr, &len);
    if (len > 0) {
        std::vector<uint8_t> buf(len);
        if (GetLogicalProcessorInformationEx(
                RelationAll,
                reinterpret_cast<PSYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX>(buf.data()),
                &len)) {
            uint32_t phys = 0;
            uint32_t socks = 0;
            uint64_t l1 = 0, l2 = 0, l3 = 0;
            size_t offset = 0;
            while (offset < len) {
                auto* info = reinterpret_cast<PSYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX>(buf.data() + offset);
                if (info->Relationship == RelationProcessorCore) {
                    ++phys;
                } else if (info->Relationship == RelationProcessorPackage) {
                    ++socks;
                } else if (info->Relationship == RelationCache) {
                    const auto& c = info->Cache;
                    if (c.Level == 1) l1 += c.CacheSize;
                    else if (c.Level == 2) l2 += c.CacheSize;
                    else if (c.Level == 3) l3 += c.CacheSize;
                }
                if (info->Size == 0) break;
                offset += info->Size;
            }
            if (phys > 0) m_physicalCores = phys;
            if (socks > 0) m_sockets = socks;
            m_l1CacheBytes = l1;
            m_l2CacheBytes = l2;
            m_l3CacheBytes = l3;
        }
    }
    if (m_physicalCores == 0) m_physicalCores = m_logicalCores;

    // Physically installed RAM (for Hardware Reserved calculation)
    ULONGLONG installedKb = 0;
    if (GetPhysicallyInstalledSystemMemory(&installedKb) && installedKb > 0) {
        m_physicallyInstalledMemBytes = static_cast<uint64_t>(installedKb) * 1024ULL;
    }

    // Parse SMBIOS Type 17 (Memory Device) for RAM Speed (MT/s), Slots Used/Total, Form Factor
    const UINT smbiosSize = GetSystemFirmwareTable('RSMB', 0, nullptr, 0);
    if (smbiosSize > 8 && smbiosSize < 2 * 1024 * 1024) {
        std::vector<uint8_t> raw(smbiosSize);
        if (GetSystemFirmwareTable('RSMB', 0, raw.data(), smbiosSize) == smbiosSize) {
            const uint32_t tableLen = *reinterpret_cast<const uint32_t*>(raw.data() + 4);
            const size_t dataStart = 8;
            const size_t dataEnd = std::min<size_t>(raw.size(), dataStart + tableLen);
            size_t pos = dataStart;
            while (pos + 4 <= dataEnd) {
                const uint8_t type = raw[pos];
                const uint8_t length = raw[pos + 1];
                if (length < 4 || pos + length > dataEnd) break;
                if (type == 127) break;
                if (type == 17 && length >= 0x1B) {
                    ++m_memSlotsTotal;
                    const uint16_t sizeField = *reinterpret_cast<const uint16_t*>(raw.data() + pos + 0x0C);
                    const bool populated = (sizeField != 0 && sizeField != 0xFFFF);
                    if (populated) {
                        ++m_memSlotsUsed;
                        const uint8_t formFactor = raw[pos + 0x0E];
                        if (m_memFormFactor.empty()) {
                            switch (formFactor) {
                                case 0x09: m_memFormFactor = "DIMM"; break;
                                case 0x0D: m_memFormFactor = "SODIMM"; break;
                                case 0x0B: m_memFormFactor = "RIMM"; break;
                                case 0x0F: m_memFormFactor = "FB-DIMM"; break;
                                case 0x02:
                                case 0x03: m_memFormFactor = "Row of chips"; break;
                                default: break;
                            }
                        }
                        uint32_t speed = *reinterpret_cast<const uint16_t*>(raw.data() + pos + 0x15);
                        if (length >= 0x22) {
                            const uint16_t cfgSpeed = *reinterpret_cast<const uint16_t*>(raw.data() + pos + 0x20);
                            if (cfgSpeed > 0 && cfgSpeed != 0xFFFF) speed = cfgSpeed;
                        }
                        if (length >= 0x58 && speed == 0xFFFF) {
                            const uint32_t extSpeed = *reinterpret_cast<const uint32_t*>(raw.data() + pos + 0x54);
                            if (extSpeed > 0) speed = extSpeed;
                        }
                        if (speed > m_memSpeedMTs && speed < 30000) {
                            m_memSpeedMTs = speed;
                        }
                    }
                }
                // Advance past string-set terminated by double-NUL
                pos += length;
                while (pos + 1 < dataEnd && !(raw[pos] == 0 && raw[pos + 1] == 0)) {
                    ++pos;
                }
                pos += 2;
            }
        }
    }

    // Map logical drive letters -> PhysicalDrive index + detect system disk & pagefile disk
    std::unordered_map<uint32_t, std::string> driveLetterMap;
    std::unordered_set<uint32_t> systemDiskIndices;
    std::unordered_set<uint32_t> pageFileDiskIndices;

    wchar_t sysDriveChar = L'C';
    if (!m_windowsDirLower.empty() && m_windowsDirLower.size() >= 2 && m_windowsDirLower[1] == L':') {
        sysDriveChar = static_cast<wchar_t>(std::towupper(m_windowsDirLower[0]));
    }

    std::unordered_set<wchar_t> pageFileDriveChars;
    HKEY hMmKey = nullptr;
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE,
                      L"SYSTEM\\CurrentControlSet\\Control\\Session Manager\\Memory Management",
                      0, KEY_READ, &hMmKey) == ERROR_SUCCESS) {
        wchar_t pfBuf[2048] = {};
        DWORD pfBytes = sizeof(pfBuf);
        if (RegQueryValueExW(hMmKey, L"ExistingPageFiles", nullptr, nullptr,
                             reinterpret_cast<LPBYTE>(pfBuf), &pfBytes) == ERROR_SUCCESS ||
            RegQueryValueExW(hMmKey, L"PagingFiles", nullptr, nullptr,
                             reinterpret_cast<LPBYTE>(pfBuf), &pfBytes) == ERROR_SUCCESS) {
            const wchar_t* p = pfBuf;
            while (*p) {
                std::wstring entry(p);
                const size_t colon = entry.find(L':');
                if (colon != std::wstring::npos && colon > 0) {
                    const wchar_t ch = static_cast<wchar_t>(std::towupper(entry[colon - 1]));
                    if (ch >= L'A' && ch <= L'Z') pageFileDriveChars.insert(ch);
                }
                p += entry.size() + 1;
            }
        }
        RegCloseKey(hMmKey);
    }

    const DWORD driveMask = GetLogicalDrives();
    for (int i = 0; i < 26; ++i) {
        if ((driveMask & (1U << i)) == 0) continue;
        const wchar_t letter = static_cast<wchar_t>(L'A' + i);
        wchar_t volPath[16] = {};
        swprintf_s(volPath, L"\\\\.\\%c:", letter);
        HANDLE hVol = CreateFileW(volPath, 0, FILE_SHARE_READ | FILE_SHARE_WRITE,
                                  nullptr, OPEN_EXISTING, 0, nullptr);
        if (hVol == INVALID_HANDLE_VALUE) continue;
        VOLUME_DISK_EXTENTS extents{};
        DWORD bytesRet = 0;
        if (DeviceIoControl(hVol, IOCTL_VOLUME_GET_VOLUME_DISK_EXTENTS,
                            nullptr, 0, &extents, sizeof(extents), &bytesRet, nullptr) &&
            extents.NumberOfDiskExtents > 0) {
            const uint32_t diskIdx = extents.Extents[0].DiskNumber;
            auto& letters = driveLetterMap[diskIdx];
            if (!letters.empty()) letters += " ";
            letters.push_back(static_cast<char>(letter));
            letters.push_back(':');
            if (letter == sysDriveChar) systemDiskIndices.insert(diskIdx);
            if (pageFileDriveChars.count(letter) > 0) pageFileDiskIndices.insert(diskIdx);
        }
        CloseHandle(hVol);
    }

    // Query static metadata (Model, Capacity, NVMe/SSD/HDD) for PhysicalDrive0..7 once
    for (uint32_t idx = 0; idx < 8; ++idx) {
        wchar_t path[64] = {};
        swprintf_s(path, L"\\\\.\\PhysicalDrive%u", idx);
        HANDLE hDisk = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                                   nullptr, OPEN_EXISTING, 0, nullptr);
        if (hDisk == INVALID_HANDLE_VALUE) {
            hDisk = CreateFileW(path, 0, FILE_SHARE_READ | FILE_SHARE_WRITE,
                                nullptr, OPEN_EXISTING, 0, nullptr);
        }
        if (hDisk == INVALID_HANDLE_VALUE) continue;

        CachedDiskStaticInfo info;
        if (auto it = driveLetterMap.find(idx); it != driveLetterMap.end()) {
            info.driveLetters = it->second;
        }
        info.isSystemDisk = systemDiskIndices.count(idx) > 0;
        info.hasPageFile = pageFileDiskIndices.count(idx) > 0;

        GET_LENGTH_INFORMATION lenInfo{};
        DWORD ret = 0;
        if (DeviceIoControl(hDisk, IOCTL_DISK_GET_LENGTH_INFO,
                            nullptr, 0, &lenInfo, sizeof(lenInfo), &ret, nullptr) &&
            lenInfo.Length.QuadPart > 0) {
            info.capacityBytes = static_cast<uint64_t>(lenInfo.Length.QuadPart);
        }

        STORAGE_PROPERTY_QUERY q{};
        q.PropertyId = StorageDeviceProperty;
        q.QueryType = PropertyStandardQuery;
        std::array<uint8_t, 1024> propBuf{};
        if (DeviceIoControl(hDisk, IOCTL_STORAGE_QUERY_PROPERTY,
                            &q, sizeof(q), propBuf.data(), static_cast<DWORD>(propBuf.size()),
                            &ret, nullptr) && ret >= sizeof(STORAGE_DEVICE_DESCRIPTOR)) {
            const auto* desc = reinterpret_cast<const STORAGE_DEVICE_DESCRIPTOR*>(propBuf.data());
            std::string vendor;
            std::string product;
            if (desc->VendorIdOffset > 0 && desc->VendorIdOffset < ret) {
                vendor = trimAscii(reinterpret_cast<const char*>(propBuf.data() + desc->VendorIdOffset));
            }
            if (desc->ProductIdOffset > 0 && desc->ProductIdOffset < ret) {
                product = trimAscii(reinterpret_cast<const char*>(propBuf.data() + desc->ProductIdOffset));
            }
            if (!vendor.empty() && !product.empty()) {
                info.model = (product.find(vendor) != std::string::npos) ? product : (vendor + " " + product);
            } else {
                info.model = !product.empty() ? product : vendor;
            }
            if (desc->BusType == BusTypeNvme) {
                info.mediaType = "SSD (NVMe)";
            }
        }

        if (info.mediaType.empty()) {
            STORAGE_PROPERTY_QUERY seekQ{};
            seekQ.PropertyId = StorageDeviceSeekPenaltyProperty;
            seekQ.QueryType = PropertyStandardQuery;
            DEVICE_SEEK_PENALTY_DESCRIPTOR seekDesc{};
            if (DeviceIoControl(hDisk, IOCTL_STORAGE_QUERY_PROPERTY,
                                &seekQ, sizeof(seekQ), &seekDesc, sizeof(seekDesc), &ret, nullptr)) {
                info.mediaType = seekDesc.IncursSeekPenalty ? "HDD" : "SSD";
            }
        }

        CloseHandle(hDisk);
        m_diskStaticCache[idx] = std::move(info);
    }
}

// ── Performance Telemetry Collectors ───────────────────────────────────────────

void TaskManagerEngine::collectCpuTelemetryLocked(TaskPerformanceSnapshot& out, uint64_t /*nowMs*/) {
    out.cpuName = m_cpuName;
    out.sockets = m_sockets;
    out.physicalCores = m_physicalCores;
    out.logicalCores = m_logicalCores;
    out.baseMhz = m_baseMhz;
    out.currentMhz = m_baseMhz;
    out.virtualizationEnabled = m_virtualizationEnabled;
    out.l1CacheBytes = m_l1CacheBytes;
    out.l2CacheBytes = m_l2CacheBytes;
    out.l3CacheBytes = m_l3CacheBytes;
    out.uptimeSeconds = GetTickCount64() / 1000ULL;

    // Current CPU frequency via CallNtPowerInformation
    std::vector<T3kProcessorPowerInfo> powerInfo(m_logicalCores);
    if (CallNtPowerInformation(
            ProcessorInformation,
            nullptr, 0,
            powerInfo.data(),
            static_cast<ULONG>(powerInfo.size() * sizeof(T3kProcessorPowerInfo))) == 0) {
        uint64_t sumMhz = 0;
        uint32_t maxMhz = 0;
        for (const auto& p : powerInfo) {
            sumMhz += p.CurrentMhz;
            if (p.MaxMhz > maxMhz) maxMhz = p.MaxMhz;
        }
        if (maxMhz > 0) out.baseMhz = maxMhz;
        if (!powerInfo.empty() && sumMhz > 0) {
            out.currentMhz = static_cast<uint32_t>(sumMhz / powerInfo.size());
        }
    }

    // Per-core CPU utilization via NtQuerySystemInformation(SystemProcessorPerformanceInformation)
    auto fn = resolveNtQuerySystemInformation();
    if (!fn) return;

    std::vector<T3kSystemProcessorPerfInfo> coreInfos(m_logicalCores);
    ULONG retLen = 0;
    const NtStatus st = fn(
        kSystemProcessorPerformanceInformationClass,
        coreInfos.data(),
        static_cast<ULONG>(coreInfos.size() * sizeof(T3kSystemProcessorPerfInfo)),
        &retLen);
    if (st != kStatusSuccess) return;

    const size_t coreCount = std::min<size_t>(
        coreInfos.size(),
        retLen / sizeof(T3kSystemProcessorPerfInfo));
    out.perCoreUsagePct.resize(coreCount, 0.0);

    if (m_prevCoreSamples.size() != coreCount) {
        m_prevCoreSamples.resize(coreCount);
        for (size_t i = 0; i < coreCount; ++i) {
            m_prevCoreSamples[i] = {
                static_cast<uint64_t>(coreInfos[i].IdleTime.QuadPart),
                static_cast<uint64_t>(coreInfos[i].KernelTime.QuadPart),
                static_cast<uint64_t>(coreInfos[i].UserTime.QuadPart),
            };
        }
        out.cpuUsagePct = 0.0;
        return;
    }

    double sumPct = 0.0;
    for (size_t i = 0; i < coreCount; ++i) {
        const uint64_t idle = static_cast<uint64_t>(coreInfos[i].IdleTime.QuadPart);
        const uint64_t kern = static_cast<uint64_t>(coreInfos[i].KernelTime.QuadPart);
        const uint64_t user = static_cast<uint64_t>(coreInfos[i].UserTime.QuadPart);
        const auto& prev = m_prevCoreSamples[i];

        const uint64_t dIdle = idle >= prev.idleTime ? (idle - prev.idleTime) : 0;
        const uint64_t dKern = kern >= prev.kernelTime ? (kern - prev.kernelTime) : 0;
        const uint64_t dUser = user >= prev.userTime ? (user - prev.userTime) : 0;

        const double pct = computeCoreUtilization(dIdle, dKern, dUser);
        out.perCoreUsagePct[i] = std::round(pct * 10.0) / 10.0;
        sumPct += pct;

        m_prevCoreSamples[i] = {idle, kern, user};
    }

    if (coreCount > 0) {
        out.cpuUsagePct = std::round((sumPct / static_cast<double>(coreCount)) * 10.0) / 10.0;
    }
}

void TaskManagerEngine::collectMemoryTelemetryLocked(TaskPerformanceSnapshot& out) {
    MEMORYSTATUSEX mem{};
    mem.dwLength = sizeof(mem);
    if (GlobalMemoryStatusEx(&mem)) {
        out.memTotalBytes = mem.ullTotalPhys;
        out.memAvailableBytes = mem.ullAvailPhys;
        out.memUsedBytes = (mem.ullTotalPhys >= mem.ullAvailPhys)
            ? (mem.ullTotalPhys - mem.ullAvailPhys) : 0;
        if (mem.ullTotalPhys > 0) {
            out.memUsagePct = std::round(
                (static_cast<double>(out.memUsedBytes) / static_cast<double>(mem.ullTotalPhys)) * 1000.0) / 10.0;
        }
    }

    PERFORMANCE_INFORMATION pi{};
    pi.cb = sizeof(pi);
    if (GetPerformanceInfo(&pi, sizeof(pi))) {
        const uint64_t pageSize = static_cast<uint64_t>(pi.PageSize);
        out.memCommittedBytes = static_cast<uint64_t>(pi.CommitTotal) * pageSize;
        out.memCommitLimitBytes = static_cast<uint64_t>(pi.CommitLimit) * pageSize;
        out.memCachedBytes = static_cast<uint64_t>(pi.SystemCache) * pageSize;
        out.memPagedPoolBytes = static_cast<uint64_t>(pi.KernelPaged) * pageSize;
        out.memNonPagedPoolBytes = static_cast<uint64_t>(pi.KernelNonpaged) * pageSize;
        out.processCount = pi.ProcessCount;
        out.threadCount = pi.ThreadCount;
        out.handleCount = pi.HandleCount;
    }

    out.memSpeedMTs = m_memSpeedMTs;
    out.memSlotsUsed = m_memSlotsUsed;
    out.memSlotsTotal = m_memSlotsTotal;
    out.memFormFactor = m_memFormFactor;
    if (m_physicallyInstalledMemBytes > out.memTotalBytes && out.memTotalBytes > 0) {
        out.memHardwareReservedBytes = m_physicallyInstalledMemBytes - out.memTotalBytes;
    }
}

void TaskManagerEngine::collectDiskTelemetryLocked(TaskPerformanceSnapshot& out, double deltaSec) {
    uint64_t totalReadRate = 0;
    uint64_t totalWriteRate = 0;
    double maxActivePct = 0.0;
    double maxAvgRespMs = 0.0;

    for (uint32_t idx = 0; idx < 8; ++idx) {
        wchar_t path[64] = {};
        swprintf_s(path, L"\\\\.\\PhysicalDrive%u", idx);
        HANDLE hDisk = CreateFileW(
            path, 0, FILE_SHARE_READ | FILE_SHARE_WRITE,
            nullptr, OPEN_EXISTING, 0, nullptr);
        if (hDisk == INVALID_HANDLE_VALUE) {
            continue;
        }

        DISK_PERFORMANCE dp{};
        DWORD bytesReturned = 0;
        const BOOL ok = DeviceIoControl(
            hDisk, IOCTL_DISK_PERFORMANCE,
            nullptr, 0,
            &dp, sizeof(dp),
            &bytesReturned, nullptr);
        CloseHandle(hDisk);
        if (!ok) continue;

        TaskDiskPerfEntry entry;
        entry.index = idx;
        entry.name = "Disk " + std::to_string(idx);
        if (auto stIt = m_diskStaticCache.find(idx); stIt != m_diskStaticCache.end()) {
            entry.model = stIt->second.model;
            entry.mediaType = stIt->second.mediaType;
            entry.driveLetters = stIt->second.driveLetters;
            entry.capacityBytes = stIt->second.capacityBytes;
            entry.isSystemDisk = stIt->second.isSystemDisk;
            entry.hasPageFile = stIt->second.hasPageFile;
            if (!entry.driveLetters.empty()) {
                entry.name += " (" + entry.driveLetters + ")";
            }
        }

        auto prevIt = m_prevDiskSamples.find(idx);
        if (prevIt != m_prevDiskSamples.end() && deltaSec > 0.05) {
            const auto& prev = prevIt->second;
            const int64_t dRead = dp.BytesRead.QuadPart - prev.bytesRead;
            const int64_t dWrite = dp.BytesWritten.QuadPart - prev.bytesWritten;
            const int64_t dBusy = (dp.ReadTime.QuadPart - prev.readTime) + (dp.WriteTime.QuadPart - prev.writeTime);
            const int64_t dQuery = dp.QueryTime.QuadPart - prev.queryTime;
            const uint64_t dOps =
                static_cast<uint64_t>(dp.ReadCount >= prev.readCount ? (dp.ReadCount - prev.readCount) : 0) +
                static_cast<uint64_t>(dp.WriteCount >= prev.writeCount ? (dp.WriteCount - prev.writeCount) : 0);

            if (dRead > 0) entry.readBytesPerSec = static_cast<uint64_t>(static_cast<double>(dRead) / deltaSec);
            if (dWrite > 0) entry.writeBytesPerSec = static_cast<uint64_t>(static_cast<double>(dWrite) / deltaSec);
            if (dQuery > 0 && dBusy > 0) {
                entry.activeTimePct = std::clamp(
                    (static_cast<double>(dBusy) / static_cast<double>(dQuery)) * 100.0, 0.0, 100.0);
                entry.activeTimePct = std::round(entry.activeTimePct * 10.0) / 10.0;
            }
            if (dOps > 0 && dBusy > 0) {
                // DISK_PERFORMANCE times are in 100ns units -> / 10000.0 = milliseconds
                entry.avgResponseMs = std::round((static_cast<double>(dBusy) / 10000.0 / static_cast<double>(dOps)) * 10.0) / 10.0;
            }
        }

        m_prevDiskSamples[idx] = {
            dp.BytesRead.QuadPart,
            dp.BytesWritten.QuadPart,
            dp.ReadTime.QuadPart,
            dp.WriteTime.QuadPart,
            dp.QueryTime.QuadPart,
            dp.ReadCount,
            dp.WriteCount,
        };

        totalReadRate += entry.readBytesPerSec;
        totalWriteRate += entry.writeBytesPerSec;
        if (entry.activeTimePct > maxActivePct) maxActivePct = entry.activeTimePct;
        if (entry.avgResponseMs > maxAvgRespMs) maxAvgRespMs = entry.avgResponseMs;
        out.disks.push_back(std::move(entry));
    }

    out.diskReadBytesPerSec = totalReadRate;
    out.diskWriteBytesPerSec = totalWriteRate;
    out.diskActiveTimePct = maxActivePct;
    out.diskAvgResponseMs = maxAvgRespMs;
}

void TaskManagerEngine::collectNetworkTelemetryLocked(TaskPerformanceSnapshot& out, double deltaSec) {
    // Collect IPv4 / IPv6 / DNS suffix per InterfaceLuid via GetAdaptersAddresses
    struct AdapterIpMeta {
        std::string ipv4;
        std::string ipv6;
        std::string dnsSuffix;
    };
    std::unordered_map<uint64_t, AdapterIpMeta> ipMetaMap;
    ULONG addrBufLen = 16384;
    std::vector<uint8_t> addrBuf(addrBufLen);
    ULONG addrRes = GetAdaptersAddresses(
        AF_UNSPEC,
        GAA_FLAG_SKIP_ANYCAST | GAA_FLAG_SKIP_MULTICAST | GAA_FLAG_SKIP_DNS_SERVER,
        nullptr,
        reinterpret_cast<PIP_ADAPTER_ADDRESSES>(addrBuf.data()),
        &addrBufLen);
    if (addrRes == ERROR_BUFFER_OVERFLOW && addrBufLen > 0 && addrBufLen < 2 * 1024 * 1024) {
        addrBuf.resize(addrBufLen);
        addrRes = GetAdaptersAddresses(
            AF_UNSPEC,
            GAA_FLAG_SKIP_ANYCAST | GAA_FLAG_SKIP_MULTICAST | GAA_FLAG_SKIP_DNS_SERVER,
            nullptr,
            reinterpret_cast<PIP_ADAPTER_ADDRESSES>(addrBuf.data()),
            &addrBufLen);
    }
    if (addrRes == ERROR_SUCCESS) {
        for (auto* aa = reinterpret_cast<PIP_ADAPTER_ADDRESSES>(addrBuf.data()); aa; aa = aa->Next) {
            AdapterIpMeta meta;
            if (aa->DnsSuffix && aa->DnsSuffix[0] != L'\0') {
                meta.dnsSuffix = wideToUtf8(aa->DnsSuffix);
            }
            for (auto* ua = aa->FirstUnicastAddress; ua; ua = ua->Next) {
                if (!ua->Address.lpSockaddr) continue;
                char ipStr[INET6_ADDRSTRLEN] = {};
                if (ua->Address.lpSockaddr->sa_family == AF_INET && meta.ipv4.empty()) {
                    const auto* sin = reinterpret_cast<const sockaddr_in*>(ua->Address.lpSockaddr);
                    if (inet_ntop(AF_INET, &sin->sin_addr, ipStr, sizeof(ipStr))) {
                        meta.ipv4 = ipStr;
                    }
                } else if (ua->Address.lpSockaddr->sa_family == AF_INET6 && meta.ipv6.empty()) {
                    const auto* sin6 = reinterpret_cast<const sockaddr_in6*>(ua->Address.lpSockaddr);
                    if (inet_ntop(AF_INET6, &sin6->sin6_addr, ipStr, sizeof(ipStr))) {
                        meta.ipv6 = ipStr;
                    }
                }
            }
            ipMetaMap[aa->Luid.Value] = std::move(meta);
        }
    }

    PMIB_IF_TABLE2 table = nullptr;
    if (GetIfTable2(&table) != NO_ERROR || !table) {
        return;
    }

    uint64_t totalRecv = 0;
    uint64_t totalSend = 0;

    for (ULONG i = 0; i < table->NumEntries; ++i) {
        const MIB_IF_ROW2& row = table->Table[i];
        if (row.OperStatus != IfOperStatusUp) continue;
        if (row.Type == IF_TYPE_SOFTWARE_LOOPBACK || row.Type == IF_TYPE_TUNNEL) continue;
        if (!row.InterfaceAndOperStatusFlags.HardwareInterface) continue;

        const uint64_t luid = row.InterfaceLuid.Value;
        TaskNetAdapterPerfEntry adapter;
        adapter.name = wideToUtf8(row.Alias);
        adapter.description = wideToUtf8(row.Description);
        adapter.connectionType = (row.Type == IF_TYPE_IEEE80211) ? "Wi-Fi" : "Ethernet";
        adapter.linkSpeedMbps = row.ReceiveLinkSpeed / 1000000ULL;
        if (auto it = ipMetaMap.find(luid); it != ipMetaMap.end()) {
            adapter.ipv4 = it->second.ipv4;
            adapter.ipv6 = it->second.ipv6;
            adapter.dnsSuffix = it->second.dnsSuffix;
        }

        auto prevIt = m_prevNetSamples.find(luid);
        if (prevIt != m_prevNetSamples.end() && deltaSec > 0.05) {
            const uint64_t dIn = row.InOctets >= prevIt->second.inOctets ? (row.InOctets - prevIt->second.inOctets) : 0;
            const uint64_t dOut = row.OutOctets >= prevIt->second.outOctets ? (row.OutOctets - prevIt->second.outOctets) : 0;
            adapter.recvBytesPerSec = static_cast<uint64_t>(static_cast<double>(dIn) / deltaSec);
            adapter.sendBytesPerSec = static_cast<uint64_t>(static_cast<double>(dOut) / deltaSec);
        }

        m_prevNetSamples[luid] = {row.InOctets, row.OutOctets};
        totalRecv += adapter.recvBytesPerSec;
        totalSend += adapter.sendBytesPerSec;
        out.adapters.push_back(std::move(adapter));
    }

    FreeMibTable(table);
    out.netRecvBytesPerSec = totalRecv;
    out.netSendBytesPerSec = totalSend;
}

void TaskManagerEngine::collectGpuTelemetryLocked(
    TaskPerformanceSnapshot& out,
    std::unordered_map<uint32_t, double>& outPidGpuPct) {
    outPidGpuPct.clear();
    // 1. DXGI adapter name & VRAM budget/usage
    ComPtr<IDXGIFactory1> factory;
    if (SUCCEEDED(CreateDXGIFactory1(IID_PPV_ARGS(&factory))) && factory) {
        ComPtr<IDXGIAdapter1> bestAdapter;
        DXGI_ADAPTER_DESC1 bestDesc{};
        SIZE_T bestDedicated = 0;

        for (UINT idx = 0;; ++idx) {
            ComPtr<IDXGIAdapter1> adapter;
            if (factory->EnumAdapters1(idx, &adapter) == DXGI_ERROR_NOT_FOUND) break;
            DXGI_ADAPTER_DESC1 desc{};
            if (FAILED(adapter->GetDesc1(&desc))) continue;
            if ((desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) != 0) continue;

            if (!bestAdapter || desc.DedicatedVideoMemory > bestDedicated) {
                bestAdapter = adapter;
                bestDesc = desc;
                bestDedicated = desc.DedicatedVideoMemory;
            }
        }

        if (bestAdapter) {
            out.gpuName = wideToUtf8(bestDesc.Description);
            out.gpuDedicatedTotalBytes = static_cast<uint64_t>(bestDesc.DedicatedVideoMemory);
            out.gpuSharedTotalBytes = static_cast<uint64_t>(bestDesc.SharedSystemMemory);

            if (!m_gpuStaticQueried) {
                m_gpuStaticQueried = true;
                m_gpuDirectXVersion = "12 (FL 12.1)";
                char pciBuf[64] = {};
                snprintf(pciBuf, sizeof(pciBuf), "PCI VEN_%04X&DEV_%04X", bestDesc.VendorId, bestDesc.DeviceId);
                m_gpuPciLocation = pciBuf;

                HKEY hClassKey = nullptr;
                const wchar_t* kDisplayClass = L"SYSTEM\\CurrentControlSet\\Control\\Class\\{4d36e968-e325-11ce-bfc1-08002be10318}";
                if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, kDisplayClass, 0, KEY_READ, &hClassKey) == ERROR_SUCCESS) {
                    const std::wstring targetNameLower = toLowerW(bestDesc.Description);
                    wchar_t subKeyName[64] = {};
                    for (DWORD idxSub = 0; idxSub < 32; ++idxSub) {
                        DWORD subLen = 64;
                        if (RegEnumKeyExW(hClassKey, idxSub, subKeyName, &subLen, nullptr, nullptr, nullptr, nullptr) != ERROR_SUCCESS) {
                            break;
                        }
                        HKEY hSub = nullptr;
                        if (RegOpenKeyExW(hClassKey, subKeyName, 0, KEY_READ, &hSub) != ERROR_SUCCESS) continue;
                        wchar_t descBuf[256] = {};
                        DWORD descBytes = sizeof(descBuf);
                        if (RegQueryValueExW(hSub, L"DriverDesc", nullptr, nullptr,
                                             reinterpret_cast<LPBYTE>(descBuf), &descBytes) == ERROR_SUCCESS) {
                            if (toLowerW(descBuf) == targetNameLower) {
                                wchar_t verBuf[128] = {};
                                DWORD verBytes = sizeof(verBuf);
                                if (RegQueryValueExW(hSub, L"DriverVersion", nullptr, nullptr,
                                                     reinterpret_cast<LPBYTE>(verBuf), &verBytes) == ERROR_SUCCESS) {
                                    m_gpuDriverVersion = trimAscii(wideToUtf8(verBuf));
                                }
                                wchar_t dateBuf[128] = {};
                                DWORD dateBytes = sizeof(dateBuf);
                                if (RegQueryValueExW(hSub, L"DriverDate", nullptr, nullptr,
                                                     reinterpret_cast<LPBYTE>(dateBuf), &dateBytes) == ERROR_SUCCESS) {
                                    m_gpuDriverDate = trimAscii(wideToUtf8(dateBuf));
                                }
                                RegCloseKey(hSub);
                                break;
                            }
                        }
                        RegCloseKey(hSub);
                    }
                    RegCloseKey(hClassKey);
                }
            }
            out.gpuDriverVersion = m_gpuDriverVersion;
            out.gpuDriverDate = m_gpuDriverDate;
            out.gpuDirectXVersion = m_gpuDirectXVersion;
            out.gpuPciLocation = m_gpuPciLocation;

            ComPtr<IDXGIAdapter3> adapter3;
            if (SUCCEEDED(bestAdapter.As(&adapter3)) && adapter3) {
                DXGI_QUERY_VIDEO_MEMORY_INFO localInfo{};
                if (SUCCEEDED(adapter3->QueryVideoMemoryInfo(0, DXGI_MEMORY_SEGMENT_GROUP_LOCAL, &localInfo))) {
                    out.gpuDedicatedUsedBytes = localInfo.CurrentUsage;
                    if (localInfo.Budget > out.gpuDedicatedTotalBytes) {
                        out.gpuDedicatedTotalBytes = localInfo.Budget;
                    }
                }
                DXGI_QUERY_VIDEO_MEMORY_INFO nonLocalInfo{};
                if (SUCCEEDED(adapter3->QueryVideoMemoryInfo(0, DXGI_MEMORY_SEGMENT_GROUP_NON_LOCAL, &nonLocalInfo))) {
                    out.gpuSharedUsedBytes = nonLocalInfo.CurrentUsage;
                }
            }
        }
    }

    // 2. Dynamic PDH GPU Engine utilization & CPU real-time frequency (% Processor Performance)
    if (!m_pdhGpuInitAttempted) {
        m_pdhGpuInitAttempted = true;
        m_pdhModule = LoadLibraryW(L"pdh.dll");
        if (m_pdhModule) {
            auto openFn = reinterpret_cast<PdhOpenQueryWFn>(GetProcAddress(m_pdhModule, "PdhOpenQueryW"));
            auto addEnFn = reinterpret_cast<PdhAddEnglishCounterWFn>(GetProcAddress(m_pdhModule, "PdhAddEnglishCounterW"));
            auto collectFn = reinterpret_cast<PdhCollectQueryDataFn>(GetProcAddress(m_pdhModule, "PdhCollectQueryData"));
            if (openFn && addEnFn && collectFn) {
                if (openFn(nullptr, 0, &m_pdhQuery) == 0 && m_pdhQuery) {
                    const bool gpuOk =
                        addEnFn(m_pdhQuery, L"\\GPU Engine(*)\\Utilization Percentage", 0, &m_pdhGpuCounter) == 0 &&
                        m_pdhGpuCounter != nullptr;
                    const bool cpuPerfOk =
                        addEnFn(m_pdhQuery, L"\\Processor Information(_Total)\\% Processor Performance", 0, &m_pdhCpuPerfCounter) == 0 &&
                        m_pdhCpuPerfCounter != nullptr;
                    if (gpuOk || cpuPerfOk) {
                        collectFn(m_pdhQuery);
                        m_pdhGpuPrimed = true;
                    }
                }
            }
        }
    }

    if (m_pdhModule && m_pdhQuery && m_pdhGpuPrimed) {
        auto collectFn = reinterpret_cast<PdhCollectQueryDataFn>(GetProcAddress(m_pdhModule, "PdhCollectQueryData"));
        auto getValFn = reinterpret_cast<PdhGetFormattedCounterValueFn>(GetProcAddress(m_pdhModule, "PdhGetFormattedCounterValue"));
        auto getArrFn = reinterpret_cast<PdhGetFormattedCounterArrayWFn>(GetProcAddress(m_pdhModule, "PdhGetFormattedCounterArrayW"));
        if (collectFn && collectFn(m_pdhQuery) == 0) {
            if (m_pdhCpuPerfCounter && getValFn && out.baseMhz > 0) {
                T3kPdhFmtCounterValue cpuPerfVal{};
                if (getValFn(m_pdhCpuPerfCounter, kPdhFmtDouble, nullptr, &cpuPerfVal) == 0 &&
                    cpuPerfVal.CStatus == 0 &&
                    cpuPerfVal.doubleValue > 5.0 &&
                    cpuPerfVal.doubleValue < 300.0) {
                    out.currentMhz = static_cast<uint32_t>(
                        std::lround(static_cast<double>(out.baseMhz) * (cpuPerfVal.doubleValue / 100.0)));
                }
            }
            DWORD bufSize = 0;
            DWORD itemCount = 0;
            const LONG st1 = (m_pdhGpuCounter && getArrFn)
                ? getArrFn(m_pdhGpuCounter, kPdhFmtDouble, &bufSize, &itemCount, nullptr)
                : -1;
            if (st1 == kPdhMoreData && bufSize > 0) {
                std::vector<uint8_t> raw(bufSize);
                auto* items = reinterpret_cast<T3kPdhFmtCounterValueItemW*>(raw.data());
                if (getArrFn(m_pdhGpuCounter, kPdhFmtDouble, &bufSize, &itemCount, items) == 0) {
                    // Sum utilization per engine type (3D, Copy, VideoDecode, etc.) and take max engine load
                    // Also aggregate per-PID GPU utilization from PDH instance names: "pid_<PID>_luid_..._engtype_<Type>"
                    std::unordered_map<std::wstring, double> engineSums;
                    std::unordered_map<uint32_t, std::unordered_map<std::wstring, double>> pidEngineSums;
                    for (DWORD i = 0; i < itemCount; ++i) {
                        if (items[i].FmtValue.CStatus != 0) continue;
                        const double val = items[i].FmtValue.doubleValue;
                        if (val <= 0.0 || !items[i].szName) continue;
                        const std::wstring_view name(items[i].szName);
                        const size_t pos = name.find(L"engtype_");
                        const std::wstring key = (pos != std::wstring_view::npos)
                            ? std::wstring(name.substr(pos))
                            : std::wstring(L"all");
                        engineSums[key] += val;

                        if (name.size() > 4 && name.substr(0, 4) == L"pid_") {
                            uint32_t parsedPid = 0;
                            size_t idx = 4;
                            while (idx < name.size() && name[idx] >= L'0' && name[idx] <= L'9') {
                                parsedPid = parsedPid * 10u + static_cast<uint32_t>(name[idx] - L'0');
                                ++idx;
                            }
                            if (parsedPid > 0 && idx > 4) {
                                pidEngineSums[parsedPid][key] += val;
                            }
                        }
                    }
                    double peak = 0.0;
                    for (const auto& [_, sum] : engineSums) {
                        if (sum > peak) peak = sum;
                    }
                    out.gpuUsagePct = std::round(std::clamp(peak, 0.0, 100.0) * 10.0) / 10.0;
                    out.gpuUsageAvailable = true;

                    for (const auto& [pid, perEng] : pidEngineSums) {
                        double pidPeak = 0.0;
                        for (const auto& [_, sum] : perEng) {
                            if (sum > pidPeak) pidPeak = sum;
                        }
                        if (pidPeak > 0.0) {
                            outPidGpuPct[pid] = std::round(std::clamp(pidPeak, 0.0, 100.0) * 10.0) / 10.0;
                        }
                    }
                }
            }
        }
    }

    // 3. Dynamic NVIDIA NVML sensor telemetry (Temperature, Power, Fan Speed)
    if (!m_nvmlInitAttempted) {
        m_nvmlInitAttempted = true;
        m_nvmlModule = LoadLibraryW(L"nvml.dll");
        if (!m_nvmlModule) {
            wchar_t progFiles[MAX_PATH] = {};
            if (GetEnvironmentVariableW(L"ProgramFiles", progFiles, MAX_PATH) > 0) {
                const std::wstring fallbackPath =
                    std::wstring(progFiles) + L"\\NVIDIA Corporation\\NVSMI\\nvml.dll";
                m_nvmlModule = LoadLibraryW(fallbackPath.c_str());
            }
        }
        if (m_nvmlModule) {
            auto initFn = reinterpret_cast<NvmlInitV2Fn>(GetProcAddress(m_nvmlModule, "nvmlInit_v2"));
            if (!initFn) {
                initFn = reinterpret_cast<NvmlInitV2Fn>(GetProcAddress(m_nvmlModule, "nvmlInit"));
            }
            auto getDevFn = reinterpret_cast<NvmlDeviceGetHandleByIndexV2Fn>(
                GetProcAddress(m_nvmlModule, "nvmlDeviceGetHandleByIndex_v2"));
            if (!getDevFn) {
                getDevFn = reinterpret_cast<NvmlDeviceGetHandleByIndexV2Fn>(
                    GetProcAddress(m_nvmlModule, "nvmlDeviceGetHandleByIndex"));
            }
            if (initFn && getDevFn && initFn() == kNvmlSuccess) {
                m_nvmlInitialized = true;
                void* dev = nullptr;
                if (getDevFn(0, &dev) == kNvmlSuccess && dev) {
                    m_nvmlDevice = dev;
                }
            }
        }
    }

    if (m_nvmlModule && m_nvmlInitialized && m_nvmlDevice) {
        auto getTempFn = reinterpret_cast<NvmlDeviceGetTemperatureFn>(
            GetProcAddress(m_nvmlModule, "nvmlDeviceGetTemperature"));
        if (getTempFn) {
            unsigned int temp = 0;
            if (getTempFn(m_nvmlDevice, kNvmlTempGpu, &temp) == kNvmlSuccess) {
                out.gpuTempC = static_cast<int32_t>(temp);
                out.gpuTempAvailable = true;
            }
        }
        auto getPowerFn = reinterpret_cast<NvmlDeviceGetPowerUsageFn>(
            GetProcAddress(m_nvmlModule, "nvmlDeviceGetPowerUsage"));
        if (getPowerFn) {
            unsigned int mw = 0;
            if (getPowerFn(m_nvmlDevice, &mw) == kNvmlSuccess) {
                out.gpuPowerWatts = std::round((static_cast<double>(mw) / 1000.0) * 10.0) / 10.0;
                out.gpuPowerAvailable = true;
            }
        }
        auto getFanFn = reinterpret_cast<NvmlDeviceGetFanSpeedFn>(
            GetProcAddress(m_nvmlModule, "nvmlDeviceGetFanSpeed"));
        if (getFanFn) {
            unsigned int fan = 0;
            if (getFanFn(m_nvmlDevice, &fan) == kNvmlSuccess) {
                out.gpuFanPct = fan;
                out.gpuFanAvailable = true;
            }
        }
    }
}

// ── Main Snapshot Collector ──────────────────────────────────────────────────

TaskSnapshotResult TaskManagerEngine::collectSnapshot() {
    std::lock_guard<std::mutex> lock(m_mutex);
    ensureStaticHardwareInfoLocked();

    TaskSnapshotResult result;
    const uint64_t nowMs = GetTickCount64();
    result.timestampMs = nowMs;
    result.isElevated = WinUtils::isCurrentProcessElevated();

    const uint64_t deltaMs = (m_prevSnapshotTickMs > 0 && nowMs > m_prevSnapshotTickMs)
        ? (nowMs - m_prevSnapshotTickMs) : 0;
    const double deltaSec = static_cast<double>(deltaMs) / 1000.0;
    const uint64_t deltaWall100ns = deltaMs * 10000ULL;

    collectCpuTelemetryLocked(result.performance, nowMs);
    collectMemoryTelemetryLocked(result.performance);
    collectDiskTelemetryLocked(result.performance, deltaSec);
    collectNetworkTelemetryLocked(result.performance, deltaSec);
    std::unordered_map<uint32_t, double> pidGpuPct;
    collectGpuTelemetryLocked(result.performance, pidGpuPct);

    // Collect processes
    const auto visibleTitles = collectVisibleWindowTitles();
    const auto rawBuf = querySystemProcessBuffer();
    std::unordered_map<uint32_t, PrevProcSample> nextProcSamples;
    std::unordered_set<uint32_t> alivePids;

    if (!rawBuf.empty()) {
        size_t offset = 0;
        while (offset < rawBuf.size()) {
            const auto* spi = reinterpret_cast<const T3kSystemProcessInformation*>(rawBuf.data() + offset);
            const uint32_t pid = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(spi->UniqueProcessId));
            const uint32_t ppid = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(spi->InheritedFromUniqueProcessId));
            const uint64_t createTime = static_cast<uint64_t>(spi->CreateTime.QuadPart);
            const uint64_t kernTime = static_cast<uint64_t>(spi->KernelTime.QuadPart);
            const uint64_t userTime = static_cast<uint64_t>(spi->UserTime.QuadPart);
            const uint64_t ioRead = static_cast<uint64_t>(spi->ReadTransferCount.QuadPart);
            const uint64_t ioWrite = static_cast<uint64_t>(spi->WriteTransferCount.QuadPart);

            alivePids.insert(pid);
            nextProcSamples[pid] = {createTime, kernTime, userTime, ioRead, ioWrite};

            if (pid != 0) {
                TaskProcessEntry entry;
                entry.pid = pid;
                entry.parentPid = ppid;

                std::wstring exeNameW;
                if (spi->ImageName.Buffer && spi->ImageName.Length > 0) {
                    exeNameW.assign(spi->ImageName.Buffer, spi->ImageName.Length / sizeof(wchar_t));
                } else if (pid == 4) {
                    exeNameW = L"System";
                } else {
                    exeNameW = L"Unknown";
                }
                entry.name = wideToUtf8(exeNameW);
                entry.displayName = stripExeExtension(entry.name);

                // Window title
                if (auto wt = visibleTitles.find(pid); wt != visibleTitles.end()) {
                    entry.hasWindow = true;
                    entry.windowTitle = wt->second;
                }

                // CPU & IO delta
                if (deltaWall100ns > 0) {
                    if (auto prevIt = m_prevProcSamples.find(pid);
                        prevIt != m_prevProcSamples.end() && prevIt->second.createTime == createTime) {
                        const uint64_t dKern = kernTime >= prevIt->second.kernelTime ? (kernTime - prevIt->second.kernelTime) : 0;
                        const uint64_t dUser = userTime >= prevIt->second.userTime ? (userTime - prevIt->second.userTime) : 0;
                        entry.cpuPercent = std::round(
                            computeCpuPercent(dKern, dUser, deltaWall100ns, m_logicalCores) * 10.0) / 10.0;

                        if (deltaSec > 0.05) {
                            const uint64_t dRead = ioRead >= prevIt->second.ioReadBytes ? (ioRead - prevIt->second.ioReadBytes) : 0;
                            const uint64_t dWrite = ioWrite >= prevIt->second.ioWriteBytes ? (ioWrite - prevIt->second.ioWriteBytes) : 0;
                            entry.ioReadBytesPerSec = static_cast<uint64_t>(static_cast<double>(dRead) / deltaSec);
                            entry.ioWriteBytesPerSec = static_cast<uint64_t>(static_cast<double>(dWrite) / deltaSec);
                        }
                    }
                }

                if (auto gpuIt = pidGpuPct.find(pid); gpuIt != pidGpuPct.end()) {
                    entry.gpuPercent = gpuIt->second;
                }

                entry.workingSetBytes = static_cast<uint64_t>(spi->WorkingSetSize);
                entry.privateBytes = spi->WorkingSetPrivateSize.QuadPart > 0
                    ? static_cast<uint64_t>(spi->WorkingSetPrivateSize.QuadPart)
                    : static_cast<uint64_t>(spi->PagefileUsage);
                entry.threadCount = spi->NumberOfThreads;
                entry.handleCount = spi->HandleCount;
                entry.risk = riskToString(FileLocksmithEngine::classifyProcessRisk(pid, exeNameW));
                entry.priority = "normal";

                // Query exePath (cached by pid + createTime), priority & EcoQoS
                std::wstring exePathW;
                bool pathHit = false;
                if (auto cacheIt = m_pathCache.find(pid);
                    cacheIt != m_pathCache.end() && cacheIt->second.createTime == createTime) {
                    exePathW = cacheIt->second.exePathW;
                    entry.exePath = cacheIt->second.exePathUtf8;
                    pathHit = true;
                }

                HANDLE hProc = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
                if (hProc) {
                    if (!pathHit) {
                        wchar_t pathBuf[1024] = {};
                        DWORD pathLen = static_cast<DWORD>(std::size(pathBuf));
                        if (QueryFullProcessImageNameW(hProc, 0, pathBuf, &pathLen) && pathLen > 0) {
                            exePathW.assign(pathBuf, pathLen);
                            entry.exePath = wideToUtf8(exePathW);
                        }
                        m_pathCache[pid] = {createTime, exePathW, entry.exePath};
                    }

                    const DWORD prio = GetPriorityClass(hProc);
                    if (prio != 0) {
                        entry.priority = priorityClassToString(prio);
                    }

                    PROCESS_POWER_THROTTLING_STATE throttle{};
                    throttle.Version = PROCESS_POWER_THROTTLING_CURRENT_VERSION;
                    if (GetProcessInformation(hProc, ProcessPowerThrottling, &throttle, sizeof(throttle))) {
                        entry.efficiencyMode =
                            ((throttle.ControlMask & PROCESS_POWER_THROTTLING_EXECUTION_SPEED) != 0) &&
                            ((throttle.StateMask & PROCESS_POWER_THROTTLING_EXECUTION_SPEED) != 0);
                    }
                    CloseHandle(hProc);
                } else if (!pathHit) {
                    m_pathCache[pid] = {createTime, {}, {}};
                }

                entry.category = classifyProcessCategory(
                    pid, entry.hasWindow, exeNameW, exePathW, m_windowsDirLower);
                result.processes.push_back(std::move(entry));
            }

            if (spi->NextEntryOffset == 0) break;
            offset += spi->NextEntryOffset;
        }
    }

    // Prune exited PIDs from path cache
    for (auto it = m_pathCache.begin(); it != m_pathCache.end();) {
        if (alivePids.count(it->first) == 0) {
            it = m_pathCache.erase(it);
        } else {
            ++it;
        }
    }

    m_prevProcSamples = std::move(nextProcSamples);
    m_prevSnapshotTickMs = nowMs;

    if (result.performance.processCount == 0) {
        result.performance.processCount = static_cast<uint32_t>(result.processes.size());
    }

    TaskManagerSystemOps::instance().recordHistorySample(result);
    return result;
}

// ── Network Connections & Ports ──────────────────────────────────────────────

std::vector<TaskConnectionEntry> TaskManagerEngine::collectConnections() {
    // Build PID -> processName lookup from quick NtQuerySystemInformation pass
    std::unordered_map<uint32_t, std::string> pidNames;
    pidNames[0] = "System Idle Process";
    pidNames[4] = "System";
    const auto rawBuf = querySystemProcessBuffer();
    if (!rawBuf.empty()) {
        size_t offset = 0;
        while (offset < rawBuf.size()) {
            const auto* spi = reinterpret_cast<const T3kSystemProcessInformation*>(rawBuf.data() + offset);
            const uint32_t pid = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(spi->UniqueProcessId));
            if (spi->ImageName.Buffer && spi->ImageName.Length > 0) {
                std::wstring nameW(spi->ImageName.Buffer, spi->ImageName.Length / sizeof(wchar_t));
                pidNames[pid] = wideToUtf8(nameW);
            }
            if (spi->NextEntryOffset == 0) break;
            offset += spi->NextEntryOffset;
        }
    }

    auto resolveName = [&pidNames](uint32_t pid) -> std::string {
        if (auto it = pidNames.find(pid); it != pidNames.end()) return it->second;
        return "PID " + std::to_string(pid);
    };

    std::vector<TaskConnectionEntry> out;

    // 1. TCP IPv4
    {
        ULONG size = 0;
        if (GetExtendedTcpTable(nullptr, &size, FALSE, AF_INET, TCP_TABLE_OWNER_PID_ALL, 0) == ERROR_INSUFFICIENT_BUFFER && size > 0) {
            std::vector<uint8_t> buf(size);
            if (GetExtendedTcpTable(buf.data(), &size, FALSE, AF_INET, TCP_TABLE_OWNER_PID_ALL, 0) == NO_ERROR) {
                const auto* tbl = reinterpret_cast<const MIB_TCPTABLE_OWNER_PID*>(buf.data());
                for (DWORD i = 0; i < tbl->dwNumEntries; ++i) {
                    const auto& row = tbl->table[i];
                    TaskConnectionEntry e;
                    e.protocol = "TCP";
                    e.localAddr = formatIpv4(row.dwLocalAddr);
                    e.localPort = ntohs(static_cast<u_short>(row.dwLocalPort));
                    e.remoteAddr = formatIpv4(row.dwRemoteAddr);
                    e.remotePort = (row.dwState == MIB_TCP_STATE_LISTEN) ? 0 : ntohs(static_cast<u_short>(row.dwRemotePort));
                    e.state = tcpStateToString(row.dwState);
                    e.pid = row.dwOwningPid;
                    e.processName = resolveName(e.pid);
                    out.push_back(std::move(e));
                }
            }
        }
    }

    // 2. TCP IPv6
    {
        ULONG size = 0;
        if (GetExtendedTcpTable(nullptr, &size, FALSE, AF_INET6, TCP_TABLE_OWNER_PID_ALL, 0) == ERROR_INSUFFICIENT_BUFFER && size > 0) {
            std::vector<uint8_t> buf(size);
            if (GetExtendedTcpTable(buf.data(), &size, FALSE, AF_INET6, TCP_TABLE_OWNER_PID_ALL, 0) == NO_ERROR) {
                const auto* tbl = reinterpret_cast<const MIB_TCP6TABLE_OWNER_PID*>(buf.data());
                for (DWORD i = 0; i < tbl->dwNumEntries; ++i) {
                    const auto& row = tbl->table[i];
                    TaskConnectionEntry e;
                    e.protocol = "TCP6";
                    e.localAddr = formatIpv6(row.ucLocalAddr);
                    e.localPort = ntohs(static_cast<u_short>(row.dwLocalPort));
                    e.remoteAddr = formatIpv6(row.ucRemoteAddr);
                    e.remotePort = (row.dwState == MIB_TCP_STATE_LISTEN) ? 0 : ntohs(static_cast<u_short>(row.dwRemotePort));
                    e.state = tcpStateToString(row.dwState);
                    e.pid = row.dwOwningPid;
                    e.processName = resolveName(e.pid);
                    out.push_back(std::move(e));
                }
            }
        }
    }

    // 3. UDP IPv4
    {
        ULONG size = 0;
        if (GetExtendedUdpTable(nullptr, &size, FALSE, AF_INET, UDP_TABLE_OWNER_PID, 0) == ERROR_INSUFFICIENT_BUFFER && size > 0) {
            std::vector<uint8_t> buf(size);
            if (GetExtendedUdpTable(buf.data(), &size, FALSE, AF_INET, UDP_TABLE_OWNER_PID, 0) == NO_ERROR) {
                const auto* tbl = reinterpret_cast<const MIB_UDPTABLE_OWNER_PID*>(buf.data());
                for (DWORD i = 0; i < tbl->dwNumEntries; ++i) {
                    const auto& row = tbl->table[i];
                    TaskConnectionEntry e;
                    e.protocol = "UDP";
                    e.localAddr = formatIpv4(row.dwLocalAddr);
                    e.localPort = ntohs(static_cast<u_short>(row.dwLocalPort));
                    e.remoteAddr = "*";
                    e.remotePort = 0;
                    e.state = "BOUND";
                    e.pid = row.dwOwningPid;
                    e.processName = resolveName(e.pid);
                    out.push_back(std::move(e));
                }
            }
        }
    }

    // 4. UDP IPv6
    {
        ULONG size = 0;
        if (GetExtendedUdpTable(nullptr, &size, FALSE, AF_INET6, UDP_TABLE_OWNER_PID, 0) == ERROR_INSUFFICIENT_BUFFER && size > 0) {
            std::vector<uint8_t> buf(size);
            if (GetExtendedUdpTable(buf.data(), &size, FALSE, AF_INET6, UDP_TABLE_OWNER_PID, 0) == NO_ERROR) {
                const auto* tbl = reinterpret_cast<const MIB_UDP6TABLE_OWNER_PID*>(buf.data());
                for (DWORD i = 0; i < tbl->dwNumEntries; ++i) {
                    const auto& row = tbl->table[i];
                    TaskConnectionEntry e;
                    e.protocol = "UDP6";
                    e.localAddr = formatIpv6(row.ucLocalAddr);
                    e.localPort = ntohs(static_cast<u_short>(row.dwLocalPort));
                    e.remoteAddr = "*";
                    e.remotePort = 0;
                    e.state = "BOUND";
                    e.pid = row.dwOwningPid;
                    e.processName = resolveName(e.pid);
                    out.push_back(std::move(e));
                }
            }
        }
    }

    return out;
}

// ── Process & Connection Controls ────────────────────────────────────────────

TaskTerminateBatchResult TaskManagerEngine::terminateProcesses(const std::vector<uint32_t>& pids, bool killTree) {
    TaskTerminateBatchResult res;
    if (pids.empty()) {
        res.ok = true;
        return res;
    }

    std::vector<uint32_t> targets = pids;
    if (killTree) {
        std::vector<std::pair<uint32_t, uint32_t>> pairs;
        const auto rawBuf = querySystemProcessBuffer();
        if (!rawBuf.empty()) {
            size_t offset = 0;
            while (offset < rawBuf.size()) {
                const auto* spi = reinterpret_cast<const T3kSystemProcessInformation*>(rawBuf.data() + offset);
                const uint32_t pid = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(spi->UniqueProcessId));
                const uint32_t ppid = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(spi->InheritedFromUniqueProcessId));
                pairs.emplace_back(pid, ppid);
                if (spi->NextEntryOffset == 0) break;
                offset += spi->NextEntryOffset;
            }
        }
        targets = collectDescendantPids(pairs, pids);
    }

    const DWORD selfPid = GetCurrentProcessId();
    for (uint32_t pid : targets) {
        if (pid == 0 || pid == 4) {
            res.failed.push_back({pid, "Protected system process"});
            continue;
        }
        if (pid == selfPid) {
            res.failed.push_back({pid, "Cannot terminate Tools3000 itself"});
            continue;
        }

        std::string err;
        if (FileLocksmithEngine::terminateProcessSafely(pid, err)) {
            res.succeededPids.push_back(pid);
        } else {
            res.failed.push_back({pid, err.empty() ? "Access denied or process exited" : err});
        }
    }

    res.ok = !res.succeededPids.empty() || res.failed.empty();
    return res;
}

bool TaskManagerEngine::setProcessPriority(uint32_t pid, const std::string& priority, std::string& outError) {
    DWORD prioClass = NORMAL_PRIORITY_CLASS;
    if (!parsePriorityClass(priority, prioClass)) {
        outError = "Invalid priority value";
        return false;
    }
    HANDLE hProc = OpenProcess(PROCESS_SET_INFORMATION, FALSE, pid);
    if (!hProc) {
        outError = "Access denied (error " + std::to_string(GetLastError()) + ")";
        return false;
    }
    const BOOL ok = SetPriorityClass(hProc, prioClass);
    const DWORD lastErr = ok ? 0 : GetLastError();
    CloseHandle(hProc);
    if (!ok) {
        outError = "SetPriorityClass failed (error " + std::to_string(lastErr) + ")";
        return false;
    }
    return true;
}

bool TaskManagerEngine::setProcessEfficiencyMode(uint32_t pid, bool enabled, std::string& outError) {
    HANDLE hProc = OpenProcess(PROCESS_SET_INFORMATION, FALSE, pid);
    if (!hProc) {
        outError = "Access denied (error " + std::to_string(GetLastError()) + ")";
        return false;
    }

    PROCESS_POWER_THROTTLING_STATE state{};
    state.Version = PROCESS_POWER_THROTTLING_CURRENT_VERSION;
    state.ControlMask = PROCESS_POWER_THROTTLING_EXECUTION_SPEED;
    state.StateMask = enabled ? PROCESS_POWER_THROTTLING_EXECUTION_SPEED : 0;

    const BOOL throttleOk = SetProcessInformation(hProc, ProcessPowerThrottling, &state, sizeof(state));
    const DWORD lastErr = throttleOk ? 0 : GetLastError();
    if (throttleOk) {
        SetPriorityClass(hProc, enabled ? IDLE_PRIORITY_CLASS : NORMAL_PRIORITY_CLASS);
    }
    CloseHandle(hProc);

    if (!throttleOk) {
        outError = "SetProcessInformation(EcoQoS) failed (error " + std::to_string(lastErr) + ")";
        return false;
    }
    return true;
}

bool TaskManagerEngine::openProcessLocation(uint32_t pid, std::string& outError) {
    const std::wstring exePath = WinUtils::processPathFromPid(pid);
    if (exePath.empty()) {
        outError = "Unable to resolve process executable path";
        return false;
    }
    if (!WinUtils::openFolderAndSelectItem(exePath)) {
        outError = "Failed to open process location";
        return false;
    }
    return true;
}

bool TaskManagerEngine::closeTcpConnection(const std::string& localAddr,
                                           uint16_t localPort,
                                           const std::string& remoteAddr,
                                           uint16_t remotePort,
                                           std::string& outError) {
    IN_ADDR localIn{};
    IN_ADDR remoteIn{};
    if (InetPtonW(AF_INET, utf8ToWide(localAddr).c_str(), &localIn) != 1 ||
        InetPtonW(AF_INET, utf8ToWide(remoteAddr).c_str(), &remoteIn) != 1) {
        outError = "Only IPv4 TCP connections can be disconnected via SetTcpEntry";
        return false;
    }

    MIB_TCPROW row{};
    row.dwState = MIB_TCP_STATE_DELETE_TCB;
    row.dwLocalAddr = localIn.S_un.S_addr;
    row.dwLocalPort = htons(localPort);
    row.dwRemoteAddr = remoteIn.S_un.S_addr;
    row.dwRemotePort = htons(remotePort);

    const DWORD st = SetTcpEntry(&row);
    if (st != NO_ERROR) {
        if (st == ERROR_ACCESS_DENIED || st == ERROR_ELEVATION_REQUIRED) {
            outError = "Administrator privileges required to disconnect TCP connection";
        } else {
            outError = "SetTcpEntry failed (error " + std::to_string(st) + ")";
        }
        return false;
    }
    return true;
}

// ── JSON Serialization ───────────────────────────────────────────────────────

nlohmann::json TaskManagerEngine::snapshotToJson(const TaskSnapshotResult& snapshot) {
    const auto& p = snapshot.performance;

    nlohmann::json disksArr = nlohmann::json::array();
    for (const auto& d : p.disks) {
        disksArr.push_back({
            {"index", d.index},
            {"name", d.name},
            {"model", d.model},
            {"mediaType", d.mediaType},
            {"driveLetters", d.driveLetters},
            {"capacityBytes", d.capacityBytes},
            {"readBytesPerSec", d.readBytesPerSec},
            {"writeBytesPerSec", d.writeBytesPerSec},
            {"activeTimePct", d.activeTimePct},
            {"avgResponseMs", d.avgResponseMs},
            {"isSystemDisk", d.isSystemDisk},
            {"hasPageFile", d.hasPageFile},
        });
    }

    nlohmann::json adaptersArr = nlohmann::json::array();
    for (const auto& a : p.adapters) {
        adaptersArr.push_back({
            {"name", a.name},
            {"description", a.description},
            {"connectionType", a.connectionType},
            {"ipv4", a.ipv4},
            {"ipv6", a.ipv6},
            {"dnsSuffix", a.dnsSuffix},
            {"linkSpeedMbps", a.linkSpeedMbps},
            {"recvBytesPerSec", a.recvBytesPerSec},
            {"sendBytesPerSec", a.sendBytesPerSec},
        });
    }

    nlohmann::json procsArr = nlohmann::json::array();
    for (const auto& proc : snapshot.processes) {
        procsArr.push_back({
            {"pid", proc.pid},
            {"parentPid", proc.parentPid},
            {"name", proc.name},
            {"displayName", proc.displayName},
            {"exePath", proc.exePath},
            {"windowTitle", proc.windowTitle},
            {"category", proc.category},
            {"priority", proc.priority},
            {"risk", proc.risk},
            {"cpuPercent", proc.cpuPercent},
            {"gpuPercent", proc.gpuPercent},
            {"workingSetBytes", proc.workingSetBytes},
            {"privateBytes", proc.privateBytes},
            {"ioReadBytesPerSec", proc.ioReadBytesPerSec},
            {"ioWriteBytesPerSec", proc.ioWriteBytesPerSec},
            {"threadCount", proc.threadCount},
            {"handleCount", proc.handleCount},
            {"hasWindow", proc.hasWindow},
            {"efficiencyMode", proc.efficiencyMode},
        });
    }

    return {
        {"timestampMs", snapshot.timestampMs},
        {"isElevated", snapshot.isElevated},
        {"performance", {
            {"cpu", {
                {"name", p.cpuName},
                {"usagePct", p.cpuUsagePct},
                {"perCoreUsagePct", p.perCoreUsagePct},
                {"sockets", p.sockets},
                {"physicalCores", p.physicalCores},
                {"logicalCores", p.logicalCores},
                {"baseMhz", p.baseMhz},
                {"currentMhz", p.currentMhz},
                {"virtualizationEnabled", p.virtualizationEnabled},
                {"l1CacheBytes", p.l1CacheBytes},
                {"l2CacheBytes", p.l2CacheBytes},
                {"l3CacheBytes", p.l3CacheBytes},
                {"processCount", p.processCount},
                {"threadCount", p.threadCount},
                {"handleCount", p.handleCount},
                {"uptimeSeconds", p.uptimeSeconds},
            }},
            {"memory", {
                {"totalBytes", p.memTotalBytes},
                {"usedBytes", p.memUsedBytes},
                {"availableBytes", p.memAvailableBytes},
                {"usagePct", p.memUsagePct},
                {"committedBytes", p.memCommittedBytes},
                {"commitLimitBytes", p.memCommitLimitBytes},
                {"cachedBytes", p.memCachedBytes},
                {"pagedPoolBytes", p.memPagedPoolBytes},
                {"nonPagedPoolBytes", p.memNonPagedPoolBytes},
                {"speedMTs", p.memSpeedMTs},
                {"slotsUsed", p.memSlotsUsed},
                {"slotsTotal", p.memSlotsTotal},
                {"formFactor", p.memFormFactor},
                {"hardwareReservedBytes", p.memHardwareReservedBytes},
            }},
            {"disk", {
                {"readBytesPerSec", p.diskReadBytesPerSec},
                {"writeBytesPerSec", p.diskWriteBytesPerSec},
                {"activeTimePct", p.diskActiveTimePct},
                {"avgResponseMs", p.diskAvgResponseMs},
                {"disks", std::move(disksArr)},
            }},
            {"network", {
                {"recvBytesPerSec", p.netRecvBytesPerSec},
                {"sendBytesPerSec", p.netSendBytesPerSec},
                {"adapters", std::move(adaptersArr)},
            }},
            {"gpu", {
                {"name", p.gpuName},
                {"usagePct", p.gpuUsagePct},
                {"usageAvailable", p.gpuUsageAvailable},
                {"dedicatedUsedBytes", p.gpuDedicatedUsedBytes},
                {"dedicatedTotalBytes", p.gpuDedicatedTotalBytes},
                {"sharedUsedBytes", p.gpuSharedUsedBytes},
                {"sharedTotalBytes", p.gpuSharedTotalBytes},
                {"tempC", p.gpuTempC},
                {"tempAvailable", p.gpuTempAvailable},
                {"powerWatts", p.gpuPowerWatts},
                {"powerAvailable", p.gpuPowerAvailable},
                {"fanPct", p.gpuFanPct},
                {"fanAvailable", p.gpuFanAvailable},
                {"driverVersion", p.gpuDriverVersion},
                {"driverDate", p.gpuDriverDate},
                {"directXVersion", p.gpuDirectXVersion},
                {"pciLocation", p.gpuPciLocation},
            }},
        }},
        {"processes", std::move(procsArr)},
    };
}

nlohmann::json TaskManagerEngine::connectionsToJson(const std::vector<TaskConnectionEntry>& connections) {
    nlohmann::json arr = nlohmann::json::array();
    for (const auto& c : connections) {
        arr.push_back({
            {"protocol", c.protocol},
            {"localAddr", c.localAddr},
            {"localPort", c.localPort},
            {"remoteAddr", c.remoteAddr},
            {"remotePort", c.remotePort},
            {"state", c.state},
            {"pid", c.pid},
            {"processName", c.processName},
        });
    }
    return arr;
}

}  // namespace tools3000::core
