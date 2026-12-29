// ─────────────────────────────────────────────────────────────────────────────
// AppUninstallerMonitor.cpp — 零驱动混合安装追踪引擎实现
// ─────────────────────────────────────────────────────────────────────────────

#include "core/uninstaller/AppUninstallerMonitor.h"

#include "core/ipc/MessageBridge.h"
#include "core/logger/Logger.h"
#include "core/utils/WinUtils.h"

#include <windows.h>
#include <objbase.h>
#include <shellapi.h>
#include <shlobj.h>
#include <taskschd.h>
#include <tlhelp32.h>
#include <wrl/client.h>

#pragma comment(lib, "taskschd.lib")

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cwctype>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <memory>
#include <sstream>
#include <unordered_set>

namespace fs = std::filesystem;

namespace tools3000::core {

namespace {

constexpr size_t kMaxRawEvents = 25000;
constexpr size_t kMaxClassesKeys = 25000;
constexpr int kMaxTasksScanned = 1500;
constexpr DWORD kWatchBufferBytes = 65536;
constexpr uint64_t kPostExitSettleMs = 2000;

std::wstring trimW(std::wstring_view s) {
    size_t start = 0;
    while (start < s.size() && (s[start] == L' ' || s[start] == L'\t' || s[start] == L'\r' || s[start] == L'\n')) {
        ++start;
    }
    size_t end = s.size();
    while (end > start && (s[end - 1] == L' ' || s[end - 1] == L'\t' || s[end - 1] == L'\r' || s[end - 1] == L'\n')) {
        --end;
    }
    return std::wstring(s.substr(start, end - start));
}

std::wstring toLowerW(std::wstring_view s) {
    std::wstring out;
    out.reserve(s.size());
    for (wchar_t ch : s) out.push_back(static_cast<wchar_t>(std::towlower(ch)));
    return out;
}

std::wstring normalizeCmp(std::wstring_view p) {
    std::wstring s = trimW(p);
    if (s.size() >= 2 && s.front() == L'"' && s.back() == L'"') s = trimW(s.substr(1, s.size() - 2));
    std::replace(s.begin(), s.end(), L'/', L'\\');
    std::wstring out;
    out.reserve(s.size());
    for (size_t i = 0; i < s.size(); ++i) {
        if (s[i] == L'\\' && i > 1 && s[i - 1] == L'\\') continue;
        out.push_back(static_cast<wchar_t>(std::towlower(s[i])));
    }
    while (out.size() > 3 && out.back() == L'\\') out.pop_back();
    return out;
}

std::wstring getKnownFolderW(REFKNOWNFOLDERID id) {
    PWSTR raw = nullptr;
    if (FAILED(SHGetKnownFolderPath(id, 0, nullptr, &raw)) || !raw) return {};
    std::wstring res(raw);
    CoTaskMemFree(raw);
    return res;
}

std::string formatLocalTimestamp() {
    const auto now = std::chrono::system_clock::now();
    const std::time_t tt = std::chrono::system_clock::to_time_t(now);
    std::tm tmBuf{};
    localtime_s(&tmBuf, &tt);
    std::ostringstream oss;
    oss << std::setw(4) << std::setfill('0') << (tmBuf.tm_year + 1900) << "-"
        << std::setw(2) << std::setfill('0') << (tmBuf.tm_mon + 1) << "-"
        << std::setw(2) << std::setfill('0') << tmBuf.tm_mday << " "
        << std::setw(2) << std::setfill('0') << tmBuf.tm_hour << ":"
        << std::setw(2) << std::setfill('0') << tmBuf.tm_min << ":"
        << std::setw(2) << std::setfill('0') << tmBuf.tm_sec;
    return oss.str();
}

std::string formatCompactTimestamp() {
    const auto now = std::chrono::system_clock::now();
    const std::time_t tt = std::chrono::system_clock::to_time_t(now);
    std::tm tmBuf{};
    localtime_s(&tmBuf, &tt);
    std::ostringstream oss;
    oss << std::setw(4) << std::setfill('0') << (tmBuf.tm_year + 1900)
        << std::setw(2) << std::setfill('0') << (tmBuf.tm_mon + 1)
        << std::setw(2) << std::setfill('0') << tmBuf.tm_mday << "_"
        << std::setw(2) << std::setfill('0') << tmBuf.tm_hour
        << std::setw(2) << std::setfill('0') << tmBuf.tm_min
        << std::setw(2) << std::setfill('0') << tmBuf.tm_sec;
    return oss.str();
}

bool isProcessAliveByPid(DWORD pid) {
    if (pid == 0) return false;
    HANDLE h = OpenProcess(SYNCHRONIZE, FALSE, pid);
    if (!h) return false;
    const DWORD wait = WaitForSingleObject(h, 0);
    CloseHandle(h);
    return wait == WAIT_TIMEOUT;
}

std::vector<DWORD> findChildPids(const std::unordered_set<DWORD>& parentPids) {
    std::vector<DWORD> children;
    if (parentPids.empty()) return children;
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) return children;
    PROCESSENTRY32W pe{};
    pe.dwSize = sizeof(pe);
    if (Process32FirstW(snap, &pe)) {
        do {
            if (parentPids.count(pe.th32ParentProcessID) && !parentPids.count(pe.th32ProcessID)) {
                children.push_back(pe.th32ProcessID);
            }
        } while (Process32NextW(snap, &pe));
    }
    CloseHandle(snap);
    return children;
}

std::string encodeRegKeyTag(const char* viewStr, const std::wstring& fullKey) {
    return std::string(viewStr) + "|" + WinUtils::wstringToUtf8(fullKey);
}

bool decodeRegKeyTag(const std::string& tagged,
                     std::string& outView,
                     std::string& outFullKey) {
    const size_t sep = tagged.find('|');
    if (sep == std::string::npos || sep == 0 || sep + 1 >= tagged.size()) return false;
    outView = tagged.substr(0, sep);
    outFullKey = tagged.substr(sep + 1);
    return true;
}

void enumerateSubkeysShallow(HKEY hRoot,
                             const wchar_t* hiveName,
                             const wchar_t* baseSubKey,
                             REGSAM viewFlag,
                             const char* viewStr,
                             int maxDepth,
                             size_t maxKeys,
                             std::vector<std::string>& outKeys) {
    HKEY hBase = nullptr;
    if (RegOpenKeyExW(hRoot, baseSubKey, 0, KEY_READ | viewFlag, &hBase) != ERROR_SUCCESS) return;

    DWORD idx = 0;
    size_t count = 0;
    std::wstring buf(256, L'\0');
    while (count < maxKeys) {
        DWORD len = static_cast<DWORD>(buf.size());
        const LONG rc = RegEnumKeyExW(hBase, idx++, buf.data(), &len, nullptr, nullptr, nullptr, nullptr);
        if (rc == ERROR_NO_MORE_ITEMS) break;
        if (rc != ERROR_SUCCESS) continue;
        ++count;

        const std::wstring name(buf.data(), len);
        const std::wstring rel = std::wstring(baseSubKey) + L"\\" + name;
        const std::wstring full = std::wstring(hiveName) + L"\\" + rel;
        outKeys.push_back(encodeRegKeyTag(viewStr, full));

        if (maxDepth >= 2) {
            HKEY hChild = nullptr;
            if (RegOpenKeyExW(hBase, name.c_str(), 0, KEY_READ | viewFlag, &hChild) == ERROR_SUCCESS) {
                DWORD cIdx = 0;
                std::wstring cBuf(256, L'\0');
                size_t cCount = 0;
                while (cCount < 500) {
                    DWORD cLen = static_cast<DWORD>(cBuf.size());
                    const LONG crc = RegEnumKeyExW(hChild, cIdx++, cBuf.data(), &cLen, nullptr, nullptr, nullptr, nullptr);
                    if (crc == ERROR_NO_MORE_ITEMS) break;
                    if (crc != ERROR_SUCCESS) continue;
                    ++cCount;
                    const std::wstring cFull = full + L"\\" + std::wstring(cBuf.data(), cLen);
                    outKeys.push_back(encodeRegKeyTag(viewStr, cFull));
                }
                RegCloseKey(hChild);
            }
        }
    }
    RegCloseKey(hBase);
}

void enumerateRegValues(HKEY hRoot,
                        const wchar_t* hiveName,
                        const wchar_t* subKey,
                        REGSAM viewFlag,
                        const char* viewStr,
                        const char* category,
                        bool requiresAdmin,
                        size_t maxValues,
                        std::vector<RegValueSnapshotEntry>& outValues) {
    HKEY hKey = nullptr;
    if (RegOpenKeyExW(hRoot, subKey, 0, KEY_READ | viewFlag, &hKey) != ERROR_SUCCESS) return;
    DWORD idx = 0;
    std::wstring vName(512, L'\0');
    const std::string fullKeyUtf8 = WinUtils::wstringToUtf8(std::wstring(hiveName) + L"\\" + subKey);
    while (idx < maxValues) {
        DWORD nLen = static_cast<DWORD>(vName.size());
        const LONG rc = RegEnumValueW(hKey, idx++, vName.data(), &nLen, nullptr, nullptr, nullptr, nullptr);
        if (rc == ERROR_NO_MORE_ITEMS) break;
        if (rc != ERROR_SUCCESS) continue;
        RegValueSnapshotEntry entry;
        entry.fullKey = fullKeyUtf8;
        entry.valueName = WinUtils::wstringToUtf8(std::wstring(vName.data(), nLen));
        entry.registryView = viewStr;
        entry.category = category;
        entry.requiresAdmin = requiresAdmin;
        outValues.push_back(std::move(entry));
    }
    RegCloseKey(hKey);
}

std::vector<std::string> enumerateServiceNames() {
    std::vector<std::string> out;
    HKEY hSvc = nullptr;
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, L"SYSTEM\\CurrentControlSet\\Services", 0, KEY_READ, &hSvc) != ERROR_SUCCESS) {
        return out;
    }
    DWORD idx = 0;
    std::wstring buf(256, L'\0');
    while (idx < 8000) {
        DWORD len = static_cast<DWORD>(buf.size());
        const LONG rc = RegEnumKeyExW(hSvc, idx++, buf.data(), &len, nullptr, nullptr, nullptr, nullptr);
        if (rc == ERROR_NO_MORE_ITEMS) break;
        if (rc != ERROR_SUCCESS) continue;
        out.push_back(WinUtils::wstringToUtf8(std::wstring(buf.data(), len)));
    }
    RegCloseKey(hSvc);
    return out;
}

std::vector<std::string> enumerateTaskPaths() {
    std::vector<std::string> out;
    Microsoft::WRL::ComPtr<ITaskService> taskSvc;
    if (FAILED(CoCreateInstance(CLSID_TaskScheduler, nullptr, CLSCTX_INPROC_SERVER,
                                IID_PPV_ARGS(&taskSvc))) || !taskSvc) {
        return out;
    }
    VARIANT emptyVar{};
    VariantInit(&emptyVar);
    if (FAILED(taskSvc->Connect(emptyVar, emptyVar, emptyVar, emptyVar))) return out;

    int budget = kMaxTasksScanned;
    auto walk = [&](auto&& self, ITaskFolder* folder, int depth) -> void {
        if (!folder || depth > 6 || budget <= 0) return;
        Microsoft::WRL::ComPtr<IRegisteredTaskCollection> tasks;
        if (SUCCEEDED(folder->GetTasks(TASK_ENUM_HIDDEN, &tasks)) && tasks) {
            LONG cnt = 0;
            tasks->get_Count(&cnt);
            for (LONG i = 1; i <= cnt && budget > 0; ++i) {
                --budget;
                VARIANT idxVar{};
                idxVar.vt = VT_I4;
                idxVar.lVal = i;
                Microsoft::WRL::ComPtr<IRegisteredTask> task;
                if (FAILED(tasks->get_Item(idxVar, &task)) || !task) continue;
                BSTR pathBstr = nullptr;
                if (SUCCEEDED(task->get_Path(&pathBstr)) && pathBstr) {
                    out.push_back(WinUtils::wstringToUtf8(std::wstring(pathBstr, SysStringLen(pathBstr))));
                    SysFreeString(pathBstr);
                }
            }
        }
        Microsoft::WRL::ComPtr<ITaskFolderCollection> subs;
        if (SUCCEEDED(folder->GetFolders(0, &subs)) && subs) {
            LONG sCnt = 0;
            subs->get_Count(&sCnt);
            for (LONG i = 1; i <= sCnt && budget > 0; ++i) {
                VARIANT idxVar{};
                idxVar.vt = VT_I4;
                idxVar.lVal = i;
                Microsoft::WRL::ComPtr<ITaskFolder> subFolder;
                if (SUCCEEDED(subs->get_Item(idxVar, &subFolder)) && subFolder) {
                    self(self, subFolder.Get(), depth + 1);
                }
            }
        }
    };

    Microsoft::WRL::ComPtr<ITaskFolder> rootFolder;
    BSTR rootBstr = SysAllocString(L"\\");
    if (rootBstr && SUCCEEDED(taskSvc->GetFolder(rootBstr, &rootFolder)) && rootFolder) {
        walk(walk, rootFolder.Get(), 0);
    }
    if (rootBstr) SysFreeString(rootBstr);
    return out;
}

std::vector<std::wstring> buildWatchDirectories(const std::wstring& extraWatchDir) {
    std::vector<std::wstring> dirs;
    std::unordered_set<std::wstring> seen;

    auto addDir = [&](const std::wstring& p) {
        if (p.empty()) return;
        std::error_code ec;
        if (!fs::is_directory(p, ec)) return;
        const std::wstring norm = normalizeCmp(p);
        if (norm.empty() || seen.count(norm)) return;
        // Skip adding a child if an ancestor is already watched (e.g. D:\ covers D:\Apps)
        for (const auto& existing : seen) {
            const std::wstring exRoot = (existing.back() == L'\\') ? existing : (existing + L"\\");
            if (norm.rfind(exRoot, 0) == 0) return;
        }
        seen.insert(norm);
        dirs.push_back(p);
    };

    // Determine system drive letter (skip watching raw C:\ to avoid OS churn)
    wchar_t sysDir[MAX_PATH]{};
    wchar_t sysDrive = L'c';
    if (GetSystemDirectoryW(sysDir, MAX_PATH) >= 2) {
        sysDrive = static_cast<wchar_t>(std::towlower(sysDir[0]));
    }

    // Add fixed non-system drives (e.g. D:\, E:\) first so custom install folders are caught automatically
    wchar_t drivesBuf[512]{};
    const DWORD drivesLen = GetLogicalDriveStringsW(static_cast<DWORD>(std::size(drivesBuf) - 1), drivesBuf);
    for (DWORD i = 0; i < drivesLen; ) {
        const wchar_t* drv = drivesBuf + i;
        const size_t len = wcslen(drv);
        if (len >= 2 && static_cast<wchar_t>(std::towlower(drv[0])) != sysDrive &&
            GetDriveTypeW(drv) == DRIVE_FIXED) {
            addDir(drv);
        }
        i += static_cast<DWORD>(len + 1);
    }

    // Curated system-drive roots
    addDir(getKnownFolderW(FOLDERID_ProgramFiles));
    addDir(getKnownFolderW(FOLDERID_ProgramFilesX86));
    addDir(getKnownFolderW(FOLDERID_ProgramData));
    addDir(getKnownFolderW(FOLDERID_RoamingAppData));
    addDir(getKnownFolderW(FOLDERID_LocalAppData));
    addDir(getKnownFolderW(FOLDERID_LocalAppDataLow));
    addDir(getKnownFolderW(FOLDERID_Programs));
    addDir(getKnownFolderW(FOLDERID_CommonPrograms));
    addDir(getKnownFolderW(FOLDERID_Desktop));
    addDir(getKnownFolderW(FOLDERID_PublicDesktop));
    addDir(getKnownFolderW(FOLDERID_Documents));
    addDir(getKnownFolderW(FOLDERID_SavedGames));

    if (!extraWatchDir.empty()) addDir(extraWatchDir);
    return dirs;
}

bool requiresAdminForPath(std::wstring_view absPath) {
    const std::wstring norm = normalizeCmp(absPath);
    return norm.find(L"\\program files") != std::wstring::npos ||
           norm.find(L"\\programdata\\") != std::wstring::npos ||
           norm.find(L"\\start menu\\programs") != std::wstring::npos ||
           norm.find(L"\\users\\public\\desktop") != std::wstring::npos;
}

bool pathExistsInOs(const LeftoverItem& item) {
    if (item.kind == "file" || item.kind == "dir" || item.kind == "shortcut") {
        std::error_code ec;
        return fs::exists(WinUtils::utf8ToWstring(item.path), ec);
    }
    if (item.kind == "reg_key") {
        void* rawRoot = nullptr;
        std::wstring hiveName, subKey;
        if (!AppUninstallerEngine::parseFullRegistryPath(WinUtils::utf8ToWstring(item.path), rawRoot, hiveName, subKey)) {
            return false;
        }
        HKEY hKey = nullptr;
        const REGSAM view = (item.registryView == "32") ? KEY_WOW64_32KEY : KEY_WOW64_64KEY;
        if (RegOpenKeyExW(static_cast<HKEY>(rawRoot), subKey.c_str(), 0, KEY_READ | view, &hKey) == ERROR_SUCCESS) {
            RegCloseKey(hKey);
            return true;
        }
        return false;
    }
    if (item.kind == "reg_value") {
        void* rawRoot = nullptr;
        std::wstring hiveName, subKey;
        if (!AppUninstallerEngine::parseFullRegistryPath(WinUtils::utf8ToWstring(item.path), rawRoot, hiveName, subKey)) {
            return false;
        }
        HKEY hKey = nullptr;
        const REGSAM view = (item.registryView == "32") ? KEY_WOW64_32KEY : KEY_WOW64_64KEY;
        if (RegOpenKeyExW(static_cast<HKEY>(rawRoot), subKey.c_str(), 0, KEY_READ | view, &hKey) != ERROR_SUCCESS) {
            return false;
        }
        DWORD type = 0;
        const LONG rc = RegQueryValueExW(hKey, WinUtils::utf8ToWstring(item.valueName).c_str(),
                                         nullptr, &type, nullptr, nullptr);
        RegCloseKey(hKey);
        return rc == ERROR_SUCCESS;
    }
    if (item.kind == "service") {
        const std::wstring subKey = L"SYSTEM\\CurrentControlSet\\Services\\" + WinUtils::utf8ToWstring(item.valueName);
        HKEY hKey = nullptr;
        if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, subKey.c_str(), 0, KEY_READ, &hKey) == ERROR_SUCCESS) {
            RegCloseKey(hKey);
            return true;
        }
        return false;
    }
    if (item.kind == "task") {
        const std::wstring fullTask = WinUtils::utf8ToWstring(item.valueName.empty() ? item.path : item.valueName);
        const size_t slash = fullTask.find_last_of(L'\\');
        if (slash == std::wstring::npos || slash + 1 >= fullTask.size()) return false;
        const std::wstring folderStr = (slash == 0) ? L"\\" : fullTask.substr(0, slash);
        const std::wstring taskName = fullTask.substr(slash + 1);
        Microsoft::WRL::ComPtr<ITaskService> svc;
        if (FAILED(CoCreateInstance(CLSID_TaskScheduler, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&svc))) || !svc) {
            return false;
        }
        VARIANT emptyVar{};
        VariantInit(&emptyVar);
        if (FAILED(svc->Connect(emptyVar, emptyVar, emptyVar, emptyVar))) return false;
        Microsoft::WRL::ComPtr<ITaskFolder> folder;
        BSTR fBstr = SysAllocString(folderStr.c_str());
        BSTR nBstr = SysAllocString(taskName.c_str());
        bool found = false;
        if (fBstr && nBstr && SUCCEEDED(svc->GetFolder(fBstr, &folder)) && folder) {
            Microsoft::WRL::ComPtr<IRegisteredTask> task;
            if (SUCCEEDED(folder->GetTask(nBstr, &task)) && task) found = true;
        }
        if (fBstr) SysFreeString(fBstr);
        if (nBstr) SysFreeString(nBstr);
        return found;
    }
    return false;
}

bool saveTraceRecordToDisk(const InstallTraceRecord& record, std::string& outError) {
    nlohmann::json obj;
    if (!AppUninstallerMonitor::buildTraceRecordJson(record, obj)) {
        outError = "Failed to serialize install trace";
        return false;
    }
    const fs::path dir(AppUninstallerMonitor::getTraceDirectory());
    std::error_code ec;
    fs::create_directories(dir, ec);
    if (ec) {
        outError = ec.message();
        return false;
    }
    const std::string safeName = AppUninstallerEngine::sanitizeFilenameComponent(record.summary.traceId);
    const fs::path target = dir / WinUtils::utf8ToWstring(safeName + ".json");
    const fs::path tmp = dir / WinUtils::utf8ToWstring(safeName + ".json.tmp");
    const std::string dumped = obj.dump(2);
    std::ofstream ofs(tmp, std::ios::binary | std::ios::trunc);
    if (!ofs) {
        outError = "Failed to open trace file for writing";
        return false;
    }
    ofs.write(dumped.data(), static_cast<std::streamsize>(dumped.size()));
    ofs.close();
    fs::rename(tmp, target, ec);
    if (ec) {
        fs::remove(target, ec);
        ec.clear();
        fs::rename(tmp, target, ec);
        if (ec) {
            outError = ec.message();
            return false;
        }
    }
    return true;
}

}  // namespace

// ─────────────────────────────────────────────────────────────────────────────
// Internal Structs
// ─────────────────────────────────────────────────────────────────────────────

struct AppUninstallerMonitor::SessionSnapshot {
    std::vector<InstalledAppItem> apps;
    std::vector<std::string> appIds;
    std::vector<std::string> regKeys;
    std::vector<RegValueSnapshotEntry> regValues;
    std::vector<std::string> services;
    std::vector<std::string> tasks;

    static SessionSnapshot capture() {
        SessionSnapshot snap;
        snap.apps = AppUninstallerEngine::instance().enumerateApps(true, true);
        snap.appIds.reserve(snap.apps.size());
        for (const auto& a : snap.apps) snap.appIds.push_back(a.id);

        enumerateSubkeysShallow(HKEY_CURRENT_USER, L"HKCU", L"Software", KEY_WOW64_64KEY, "64", 2, 4000, snap.regKeys);
        enumerateSubkeysShallow(HKEY_LOCAL_MACHINE, L"HKLM", L"Software", KEY_WOW64_64KEY, "64", 2, 4000, snap.regKeys);
        enumerateSubkeysShallow(HKEY_LOCAL_MACHINE, L"HKLM", L"Software", KEY_WOW64_32KEY, "32", 2, 4000, snap.regKeys);

        enumerateSubkeysShallow(HKEY_CURRENT_USER, L"HKCU", L"Software\\Classes", KEY_WOW64_64KEY, "64", 1, kMaxClassesKeys, snap.regKeys);
        enumerateSubkeysShallow(HKEY_LOCAL_MACHINE, L"HKLM", L"Software\\Classes", KEY_WOW64_64KEY, "64", 1, kMaxClassesKeys, snap.regKeys);

        enumerateSubkeysShallow(HKEY_CURRENT_USER, L"HKCU", L"Software\\Microsoft\\Windows\\CurrentVersion\\App Paths", KEY_WOW64_64KEY, "64", 1, 2000, snap.regKeys);
        enumerateSubkeysShallow(HKEY_LOCAL_MACHINE, L"HKLM", L"Software\\Microsoft\\Windows\\CurrentVersion\\App Paths", KEY_WOW64_64KEY, "64", 1, 2000, snap.regKeys);
        enumerateSubkeysShallow(HKEY_LOCAL_MACHINE, L"HKLM", L"Software\\Microsoft\\Windows\\CurrentVersion\\App Paths", KEY_WOW64_32KEY, "32", 1, 2000, snap.regKeys);

        enumerateRegValues(HKEY_CURRENT_USER, L"HKCU", L"Software\\Microsoft\\Windows\\CurrentVersion\\Run", KEY_WOW64_64KEY, "64", "startup", false, 500, snap.regValues);
        enumerateRegValues(HKEY_CURRENT_USER, L"HKCU", L"Software\\Microsoft\\Windows\\CurrentVersion\\RunOnce", KEY_WOW64_64KEY, "64", "startup", false, 500, snap.regValues);
        enumerateRegValues(HKEY_LOCAL_MACHINE, L"HKLM", L"Software\\Microsoft\\Windows\\CurrentVersion\\Run", KEY_WOW64_64KEY, "64", "startup", true, 500, snap.regValues);
        enumerateRegValues(HKEY_LOCAL_MACHINE, L"HKLM", L"Software\\Microsoft\\Windows\\CurrentVersion\\Run", KEY_WOW64_32KEY, "32", "startup", true, 500, snap.regValues);
        enumerateRegValues(HKEY_LOCAL_MACHINE, L"HKLM", L"Software\\Microsoft\\Windows\\CurrentVersion\\RunOnce", KEY_WOW64_64KEY, "64", "startup", true, 500, snap.regValues);
        enumerateRegValues(HKEY_LOCAL_MACHINE, L"HKLM", L"SYSTEM\\CurrentControlSet\\Services\\SharedAccess\\Parameters\\FirewallPolicy\\FirewallRules",
                           KEY_WOW64_64KEY, "64", "firewall", true, 5000, snap.regValues);

        snap.services = enumerateServiceNames();
        snap.tasks = enumerateTaskPaths();
        return snap;
    }
};

struct AppUninstallerMonitor::WatcherContext {
    std::wstring rootDir;
    HANDLE stopEvent = nullptr;
    std::atomic<uint64_t>* rawEvents = nullptr;
    std::atomic<bool>* overflowed = nullptr;
    std::mutex* pathsMutex = nullptr;
    std::vector<std::wstring>* collectedPaths = nullptr;
    std::thread worker;
};

// ─────────────────────────────────────────────────────────────────────────────
// Singleton Lifecycle
// ─────────────────────────────────────────────────────────────────────────────

AppUninstallerMonitor& AppUninstallerMonitor::instance() {
    static AppUninstallerMonitor inst;
    return inst;
}

AppUninstallerMonitor::~AppUninstallerMonitor() {
    cancel();
}

void AppUninstallerMonitor::joinWorkerThread() {
    if (m_sessionThread.joinable()) {
        if (m_sessionThread.get_id() != std::this_thread::get_id()) {
            m_sessionThread.join();
        }
    }
}

void AppUninstallerMonitor::pushStateEvent(const InstallMonitorState& st) {
    MessageBridge::instance().pushEvent("appUninstaller:monitorChanged", stateToJson(st));
}

bool AppUninstallerMonitor::isRunning() const {
    return m_running.load();
}

InstallMonitorState AppUninstallerMonitor::getState() const {
    std::lock_guard<std::mutex> lock(m_stateMutex);
    InstallMonitorState copy = m_state;
    if (m_running.load() && m_sessionStartTick > 0) {
        copy.elapsedMs = GetTickCount64() - m_sessionStartTick;
        copy.rawEventCount = m_rawEvents.load();
        copy.overflowed = m_overflowed.load();
    }
    return copy;
}

bool AppUninstallerMonitor::start(const std::string& installerUtf8Path,
                                  const std::string& extraWatchDirUtf8,
                                  std::string& outError) {
    return startWithSource(installerUtf8Path, extraWatchDirUtf8, InstallSourceInfo{}, outError);
}

bool AppUninstallerMonitor::startWithSource(const std::string& installerUtf8Path,
                                            const std::string& extraWatchDirUtf8,
                                            const InstallSourceInfo& sourceInfo,
                                            std::string& outError) {
    if (m_running.load()) {
        outError = "Install monitor is already running";
        return false;
    }
    joinWorkerThread();

    const std::wstring installerW = WinUtils::utf8ToWstring(installerUtf8Path);
    std::error_code ec;
    if (installerW.empty() || !fs::is_regular_file(installerW, ec)) {
        outError = "Selected installer file does not exist";
        return false;
    }
    const std::wstring ext = toLowerW(fs::path(installerW).extension().wstring());
    if (ext != L".exe" && ext != L".msi") {
        outError = "Only .exe and .msi installers are supported";
        return false;
    }

    const std::wstring extraDirW = WinUtils::utf8ToWstring(extraWatchDirUtf8);
    std::vector<std::wstring> watchDirs = buildWatchDirectories(extraDirW);
    if (watchDirs.empty()) {
        outError = "No watchable directories found";
        return false;
    }

    InstallSourceInfo sanitizedSource;
    if (!sourceInfo.sourceType.empty() && sourceInfo.sourceType.size() <= 32) {
        sanitizedSource.sourceType = sourceInfo.sourceType;
    }
    sanitizedSource.sourceUrl = extractSafeHttpUrl(sourceInfo.sourceUrl);
    sanitizedSource.sourcePageUrl = extractSafeHttpUrl(sourceInfo.sourcePageUrl);
    sanitizedSource.sourceDomain = extractUrlDomain(
        !sanitizedSource.sourcePageUrl.empty() ? sanitizedSource.sourcePageUrl : sanitizedSource.sourceUrl);
    if (sanitizedSource.sourceDomain.empty() && !sourceInfo.sourceDomain.empty() && sourceInfo.sourceDomain.size() <= 128) {
        sanitizedSource.sourceDomain = sourceInfo.sourceDomain;
    }
    if (!sourceInfo.sourceBrowser.empty() && sourceInfo.sourceBrowser.size() <= 64) {
        sanitizedSource.sourceBrowser = sourceInfo.sourceBrowser;
    }
    sanitizedSource.downloadTaskId = sourceInfo.downloadTaskId;
    if (sanitizedSource.sourceType.empty() &&
        (!sanitizedSource.sourceUrl.empty() || !sanitizedSource.sourcePageUrl.empty() || sanitizedSource.downloadTaskId > 0)) {
        sanitizedSource.sourceType = "downloader";
    }

    if (m_stopEvent) {
        CloseHandle(static_cast<HANDLE>(m_stopEvent));
        m_stopEvent = nullptr;
    }
    HANDLE hStop = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (!hStop) {
        outError = "Failed to create stop event";
        return false;
    }
    m_stopEvent = hStop;

    m_finishRequested.store(false);
    m_cancelRequested.store(false);
    m_rawEvents.store(0);
    m_overflowed.store(false);
    m_sessionStartTick = GetTickCount64();
    m_running.store(true);

    InstallMonitorState initState;
    initState.status = "snapshotting";
    initState.installerPath = installerUtf8Path;
    initState.installerName = WinUtils::pathToUtf8(fs::path(installerW).filename());
    initState.watchCount = static_cast<uint32_t>(watchDirs.size());
    {
        std::lock_guard<std::mutex> lock(m_stateMutex);
        m_state = initState;
    }
    pushStateEvent(initState);

    m_sessionThread = std::thread(
        [this, installerW, watchDirs = std::move(watchDirs), sanitizedSource = std::move(sanitizedSource)]() mutable {
            runSession(std::move(installerW), std::move(watchDirs), std::move(sanitizedSource));
        });
    return true;
}

InstallMonitorState AppUninstallerMonitor::finishAndSave() {
    if (m_running.load()) {
        m_finishRequested.store(true);
        if (m_stopEvent) SetEvent(static_cast<HANDLE>(m_stopEvent));
    }
    joinWorkerThread();
    return getState();
}

InstallMonitorState AppUninstallerMonitor::cancel() {
    if (m_running.load()) {
        m_cancelRequested.store(true);
        if (m_stopEvent) SetEvent(static_cast<HANDLE>(m_stopEvent));
    }
    joinWorkerThread();
    return getState();
}

void AppUninstallerMonitor::runSession(std::wstring installerPath,
                                       std::vector<std::wstring> watchDirs,
                                       InstallSourceInfo sourceInfo) {
    const HRESULT comHr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    const bool comInited = SUCCEEDED(comHr);

    auto updateStatus = [&](const std::string& status, const std::string& err = {}) {
        InstallMonitorState st;
        {
            std::lock_guard<std::mutex> lock(m_stateMutex);
            m_state.status = status;
            m_state.elapsedMs = GetTickCount64() - m_sessionStartTick;
            m_state.rawEventCount = m_rawEvents.load();
            m_state.overflowed = m_overflowed.load();
            if (!err.empty()) m_state.error = err;
            st = m_state;
        }
        pushStateEvent(st);
    };

    // 1. Before snapshot
    SessionSnapshot beforeSnap = SessionSnapshot::capture();

    if (m_cancelRequested.load()) {
        m_running.store(false);
        updateStatus("cancelled");
        if (comInited) CoUninitialize();
        return;
    }

    // 2. Start on-demand ReadDirectoryChangesW watchers sharing m_stopEvent for instant stop
    HANDLE hStopWatch = static_cast<HANDLE>(m_stopEvent);
    std::mutex pathsMutex;
    std::vector<std::wstring> collectedPaths;
    collectedPaths.reserve(1024);

    std::vector<std::unique_ptr<WatcherContext>> watchers;
    watchers.reserve(watchDirs.size());

    for (const auto& dir : watchDirs) {
        auto ctx = std::make_unique<WatcherContext>();
        ctx->rootDir = dir;
        ctx->stopEvent = hStopWatch;
        ctx->rawEvents = &m_rawEvents;
        ctx->overflowed = &m_overflowed;
        ctx->pathsMutex = &pathsMutex;
        ctx->collectedPaths = &collectedPaths;

        WatcherContext* rawCtx = ctx.get();
        ctx->worker = std::thread([rawCtx]() {
            HANDLE hDir = CreateFileW(
                rawCtx->rootDir.c_str(),
                FILE_LIST_DIRECTORY,
                FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                nullptr,
                OPEN_EXISTING,
                FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OVERLAPPED,
                nullptr);
            if (hDir == INVALID_HANDLE_VALUE) {
                LOG_WARN("InstallMonitor: cannot open watch dir (err={})", GetLastError());
                return;
            }
            HANDLE hOvEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
            if (!hOvEvent) {
                CloseHandle(hDir);
                return;
            }

            alignas(DWORD) uint8_t buffer[kWatchBufferBytes];
            const std::wstring rootBase =
                (!rawCtx->rootDir.empty() && rawCtx->rootDir.back() == L'\\')
                    ? rawCtx->rootDir
                    : (rawCtx->rootDir + L"\\");

            while (WaitForSingleObject(rawCtx->stopEvent, 0) == WAIT_TIMEOUT) {
                OVERLAPPED ov{};
                ov.hEvent = hOvEvent;
                ResetEvent(hOvEvent);

                const BOOL issued = ReadDirectoryChangesW(
                    hDir,
                    buffer,
                    kWatchBufferBytes,
                    TRUE,
                    FILE_NOTIFY_CHANGE_FILE_NAME | FILE_NOTIFY_CHANGE_DIR_NAME | FILE_NOTIFY_CHANGE_CREATION,
                    nullptr,
                    &ov,
                    nullptr);
                if (!issued) {
                    const DWORD err = GetLastError();
                    if (err != ERROR_IO_PENDING) break;
                }

                HANDLE waitHandles[2] = {rawCtx->stopEvent, hOvEvent};
                const DWORD waited = WaitForMultipleObjects(2, waitHandles, FALSE, INFINITE);
                if (waited == WAIT_OBJECT_0) {
                    CancelIoEx(hDir, &ov);
                    DWORD ignored = 0;
                    GetOverlappedResult(hDir, &ov, &ignored, TRUE);
                    break;
                }
                if (waited != WAIT_OBJECT_0 + 1) break;

                DWORD bytes = 0;
                if (!GetOverlappedResult(hDir, &ov, &bytes, FALSE)) continue;
                if (bytes == 0) {
                    rawCtx->overflowed->store(true);
                    continue;
                }

                DWORD offset = 0;
                std::vector<std::wstring> batch;
                while (offset + sizeof(DWORD) * 3 <= bytes) {
                    const auto* info = reinterpret_cast<const FILE_NOTIFY_INFORMATION*>(buffer + offset);
                    const DWORD nameBytes = info->FileNameLength;
                    if (offset + offsetof(FILE_NOTIFY_INFORMATION, FileName) + nameBytes > bytes) break;

                    if (info->Action == FILE_ACTION_ADDED || info->Action == FILE_ACTION_RENAMED_NEW_NAME) {
                        const std::wstring relName(info->FileName, nameBytes / sizeof(wchar_t));
                        std::wstring full = rootBase + relName;
                        if (!AppUninstallerMonitor::isNoisePath(full)) {
                            batch.push_back(std::move(full));
                        }
                    }
                    if (info->NextEntryOffset == 0) break;
                    if (offset + info->NextEntryOffset <= offset) break;
                    offset += info->NextEntryOffset;
                }

                if (!batch.empty()) {
                    const uint64_t newTotal = rawCtx->rawEvents->fetch_add(batch.size()) + batch.size();
                    std::lock_guard<std::mutex> lock(*rawCtx->pathsMutex);
                    if (rawCtx->collectedPaths->size() < kMaxRawEvents) {
                        const size_t room = kMaxRawEvents - rawCtx->collectedPaths->size();
                        const size_t take = std::min(room, batch.size());
                        for (size_t i = 0; i < take; ++i) {
                            rawCtx->collectedPaths->push_back(std::move(batch[i]));
                        }
                        if (take < batch.size() || newTotal > kMaxRawEvents) {
                            rawCtx->overflowed->store(true);
                        }
                    } else {
                        rawCtx->overflowed->store(true);
                    }
                }
            }

            CloseHandle(hOvEvent);
            CloseHandle(hDir);
        });
        watchers.push_back(std::move(ctx));
    }

    auto shutdownWatchers = [&]() {
        if (hStopWatch) SetEvent(hStopWatch);
        for (auto& w : watchers) {
            if (w->worker.joinable()) w->worker.join();
        }
        watchers.clear();
    };

    // 3. Launch installer (.exe or .msi)
    updateStatus("monitoring");
    const std::wstring ext = toLowerW(fs::path(installerPath).extension().wstring());
    const std::wstring installerStem = fs::path(installerPath).stem().wstring();
    const std::wstring installerArgs = (ext == L".msi") ? (L"/i \"" + installerPath + L"\"") : L"";
    const std::wstring installerFile = (ext == L".msi") ? L"msiexec.exe" : installerPath;

    SHELLEXECUTEINFOW sei{};
    sei.cbSize = sizeof(sei);
    sei.fMask = SEE_MASK_NOCLOSEPROCESS | SEE_MASK_NOASYNC;
    sei.lpVerb = L"open";
    sei.lpFile = installerFile.c_str();
    sei.lpParameters = installerArgs.empty() ? nullptr : installerArgs.c_str();
    sei.nShow = SW_SHOWNORMAL;

    if (!ShellExecuteExW(&sei)) {
        const DWORD err = GetLastError();
        if (err == ERROR_ELEVATION_REQUIRED) {
            sei.lpVerb = L"runas";
            if (!ShellExecuteExW(&sei)) {
                const DWORD err2 = GetLastError();
                shutdownWatchers();
                m_running.store(false);
                if (err2 == ERROR_CANCELLED) updateStatus("cancelled", "Elevation cancelled by user");
                else updateStatus("error", "Failed to launch installer (error " + std::to_string(err2) + ")");
                if (comInited) CoUninitialize();
                return;
            }
        } else {
            shutdownWatchers();
            m_running.store(false);
            if (err == ERROR_CANCELLED) updateStatus("cancelled", "Launch cancelled by user");
            else updateStatus("error", "Failed to launch installer (error " + std::to_string(err) + ")");
            if (comInited) CoUninitialize();
            return;
        }
    }

    // 4. Wait for installer & child processes (or user Finish / Cancel)
    if (sei.hProcess) {
        const DWORD rootPid = GetProcessId(sei.hProcess);
        std::unordered_set<DWORD> trackedPids;
        if (rootPid != 0) trackedPids.insert(rootPid);

        uint64_t lastEventPush = GetTickCount64();
        HANDLE waitPair[2] = {hStopWatch, sei.hProcess};
        while (!m_finishRequested.load() && !m_cancelRequested.load()) {
            const DWORD waited = WaitForMultipleObjects(2, waitPair, FALSE, 400);
            if (waited == WAIT_OBJECT_0) break;

            const auto children = findChildPids(trackedPids);
            for (DWORD cp : children) trackedPids.insert(cp);

            const uint64_t now = GetTickCount64();
            if (now - lastEventPush >= 800) {
                lastEventPush = now;
                updateStatus("monitoring");
            }

            if (waited == WAIT_OBJECT_0 + 1) {
                bool anyChildAlive = false;
                for (DWORD pid : trackedPids) {
                    if (pid != rootPid && isProcessAliveByPid(pid)) {
                        anyChildAlive = true;
                        break;
                    }
                }
                if (!anyChildAlive) {
                    // Brief settle delay for delayed shortcut/file flushes
                    WaitForSingleObject(hStopWatch, static_cast<DWORD>(kPostExitSettleMs));
                    break;
                }
            }
        }
        CloseHandle(sei.hProcess);
    }

    shutdownWatchers();

    if (m_cancelRequested.load()) {
        m_running.store(false);
        updateStatus("cancelled");
        if (comInited) CoUninitialize();
        return;
    }

    // 5. After snapshot & diff
    updateStatus("diffing");
    SessionSnapshot afterSnap = SessionSnapshot::capture();

    const auto newAppIdStrings = diffSnapshotStrings(beforeSnap.appIds, afterSnap.appIds);
    std::unordered_set<std::string> newAppIdSet(newAppIdStrings.begin(), newAppIdStrings.end());
    std::vector<InstalledAppItem> newApps;
    for (const auto& a : afterSnap.apps) {
        if (newAppIdSet.count(a.id)) newApps.push_back(a);
    }

    std::vector<std::wstring> rawPathsCopy;
    {
        std::lock_guard<std::mutex> lock(pathsMutex);
        rawPathsCopy = std::move(collectedPaths);
    }
    const auto collapsedPaths = collapseTrackedPaths(rawPathsCopy);

    const int bestIdx = pickBestNewAppIndex(newApps, installerStem, collapsedPaths);
    const bool hasMatchedApp = (bestIdx >= 0 && bestIdx < static_cast<int>(newApps.size()));

    InstallTraceRecord record;
    record.summary.installerPath = WinUtils::wstringToUtf8(installerPath);
    record.summary.createdAt = formatLocalTimestamp();
    record.summary.durationMs = GetTickCount64() - m_sessionStartTick;
    record.summary.overflowed = m_overflowed.load();
    record.summary.sourceType = sourceInfo.sourceType;
    record.summary.sourceUrl = sourceInfo.sourceUrl;
    record.summary.sourcePageUrl = sourceInfo.sourcePageUrl;
    record.summary.sourceDomain = sourceInfo.sourceDomain;
    record.summary.sourceBrowser = sourceInfo.sourceBrowser;
    record.summary.downloadTaskId = sourceInfo.downloadTaskId;

    if (hasMatchedApp) {
        const auto& app = newApps[bestIdx];
        record.summary.appId = app.id;
        record.summary.appName = app.name;
        record.summary.publisher = app.publisher;
        const std::wstring inferredLoc = AppUninstallerEngine::inferInstallDirectory(app);
        record.summary.installLocation = !app.installLocation.empty()
            ? app.installLocation
            : WinUtils::wstringToUtf8(inferredLoc);
        record.summary.traceId = AppUninstallerEngine::sanitizeFilenameComponent(app.id);
    } else {
        const std::string stemUtf8 = WinUtils::wstringToUtf8(installerStem);
        record.summary.appId = "trace:" + AppUninstallerEngine::sanitizeFilenameComponent(stemUtf8) + "_" + formatCompactTimestamp();
        record.summary.appName = stemUtf8;
        record.summary.traceId = AppUninstallerEngine::sanitizeFilenameComponent(record.summary.appId);
    }

    const std::wstring installLocNorm = hasMatchedApp
        ? normalizeCmp(WinUtils::utf8ToWstring(record.summary.installLocation))
        : std::wstring{};

    std::unordered_set<std::wstring> seenPaths;
    for (const auto& pW : collapsedPaths) {
        if (AppUninstallerEngine::isProtectedPath(pW) || isNoisePath(pW)) continue;
        std::error_code ec;
        if (!fs::exists(pW, ec)) continue;
        const std::wstring norm = normalizeCmp(pW);
        if (!seenPaths.insert(norm).second) continue;

        const bool isDir = fs::is_directory(pW, ec);
        const std::wstring extLower = toLowerW(fs::path(pW).extension().wstring());
        const std::string kind = isDir ? "dir" : (extLower == L".lnk" ? "shortcut" : "file");
        const std::string category = classifyTrackedFileCategory(pW, installLocNorm);
        const bool safeDefault = (category != "user_data" && category != "temp");

        LeftoverItem item;
        item.id = "trace:" + kind + ":" + WinUtils::wstringToUtf8(norm);
        item.kind = kind;
        item.category = category;
        item.path = WinUtils::pathToUtf8(fs::path(pW));
        item.confidence = safeDefault ? "high" : "medium";
        item.reason = "install_trace";
        item.defaultSelected = safeDefault;
        item.requiresAdmin = requiresAdminForPath(pW);
        record.items.push_back(std::move(item));
    }

    // Registry key diff
    const auto newRegTags = diffSnapshotStrings(beforeSnap.regKeys, afterSnap.regKeys);
    for (const auto& tag : newRegTags) {
        std::string viewStr, fullKeyUtf8;
        if (!decodeRegKeyTag(tag, viewStr, fullKeyUtf8)) continue;
        const std::wstring fullKeyW = WinUtils::utf8ToWstring(fullKeyUtf8);
        if (AppUninstallerEngine::isProtectedRegistryKey(fullKeyW) || isNoiseRegistryKey(fullKeyW)) continue;

        const std::wstring keyLow = toLowerW(fullKeyW);
        std::string category = "registry";
        if (keyLow.find(L"\\software\\classes\\") != std::wstring::npos) category = "classes";
        else if (keyLow.find(L"\\currentversion\\app paths\\") != std::wstring::npos) category = "app_paths";

        LeftoverItem item;
        item.id = "trace:reg_key:" + viewStr + ":" + WinUtils::wstringToUtf8(keyLow);
        item.kind = "reg_key";
        item.category = category;
        item.path = fullKeyUtf8;
        item.registryView = viewStr;
        item.confidence = "high";
        item.reason = "install_trace";
        item.defaultSelected = true;
        item.requiresAdmin = (keyLow.rfind(L"hklm\\", 0) == 0);
        record.items.push_back(std::move(item));
    }

    // Registry value diff (Run / RunOnce / FirewallRules)
    const auto newRegVals = diffSnapshotValues(beforeSnap.regValues, afterSnap.regValues);
    for (const auto& rv : newRegVals) {
        const std::wstring valLow = toLowerW(WinUtils::utf8ToWstring(rv.valueName));
        if (rv.valueName.empty() || valLow.find(L"fuyukit") != std::wstring::npos || valLow.find(L"tools3000") != std::wstring::npos) {
            continue;
        }
        LeftoverItem item;
        item.id = "trace:reg_value:" + rv.registryView + ":" + rv.fullKey + "|" + rv.valueName;
        item.kind = "reg_value";
        item.category = rv.category;
        item.path = rv.fullKey;
        item.valueName = rv.valueName;
        item.registryView = rv.registryView;
        item.confidence = "high";
        item.reason = "install_trace";
        item.defaultSelected = true;
        item.requiresAdmin = rv.requiresAdmin;
        record.items.push_back(std::move(item));
    }

    // Services diff (unchecked by default for safety)
    const auto newServices = diffSnapshotStrings(beforeSnap.services, afterSnap.services);
    for (const auto& svcName : newServices) {
        const std::wstring svcLow = toLowerW(WinUtils::utf8ToWstring(svcName));
        if (svcLow.find(L"fuyukit") != std::wstring::npos || svcLow.find(L"tools3000") != std::wstring::npos) continue;
        LeftoverItem item;
        item.id = "trace:service:" + svcName;
        item.kind = "service";
        item.category = "service";
        item.path = "HKLM\\SYSTEM\\CurrentControlSet\\Services\\" + svcName;
        item.valueName = svcName;
        item.registryView = "64";
        item.confidence = "medium";
        item.reason = "install_trace";
        item.defaultSelected = false;
        item.requiresAdmin = true;
        record.items.push_back(std::move(item));
    }

    // Scheduled tasks diff (unchecked by default for safety)
    const auto newTasks = diffSnapshotStrings(beforeSnap.tasks, afterSnap.tasks);
    for (const auto& taskPath : newTasks) {
        const std::wstring tpLow = toLowerW(WinUtils::utf8ToWstring(taskPath));
        if (tpLow.find(L"fuyukit") != std::wstring::npos || tpLow.find(L"tools3000") != std::wstring::npos) continue;
        if (tpLow.rfind(L"\\microsoft\\", 0) == 0) continue;
        LeftoverItem item;
        item.id = "trace:task:" + taskPath;
        item.kind = "task";
        item.category = "scheduled_task";
        item.path = taskPath;
        item.valueName = taskPath;
        item.confidence = "medium";
        item.reason = "install_trace";
        item.defaultSelected = false;
        item.requiresAdmin = true;
        record.items.push_back(std::move(item));
    }

    record.summary.itemCount = static_cast<uint32_t>(record.items.size());

    std::string saveErr;
    const bool savedOk = saveTraceRecordToDisk(record, saveErr);
    m_running.store(false);

    InstallMonitorState finalSt;
    {
        std::lock_guard<std::mutex> lock(m_stateMutex);
        m_state.status = savedOk ? "saved" : "error";
        m_state.elapsedMs = record.summary.durationMs;
        m_state.rawEventCount = m_rawEvents.load();
        m_state.overflowed = m_overflowed.load();
        m_state.hasSavedTrace = savedOk;
        m_state.savedTrace = record.summary;
        m_state.error = saveErr;
        finalSt = m_state;
    }
    pushStateEvent(finalSt);

    if (comInited) CoUninitialize();
}

// ─────────────────────────────────────────────────────────────────────────────
// Trace Persistence & Lookup
// ─────────────────────────────────────────────────────────────────────────────

std::wstring AppUninstallerMonitor::getTraceDirectory() {
    return (WinUtils::getAppDataDirectory() / L"uninstaller_traces").wstring();
}

std::vector<InstallTraceSummary> AppUninstallerMonitor::listTraces() {
    std::vector<InstallTraceSummary> out;
    const fs::path dir(getTraceDirectory());
    std::error_code ec;
    if (!fs::is_directory(dir, ec)) return out;

    for (const auto& entry : fs::directory_iterator(dir, fs::directory_options::skip_permission_denied, ec)) {
        if (ec) break;
        if (!entry.is_regular_file(ec)) continue;
        if (toLowerW(entry.path().extension().wstring()) != L".json") continue;

        std::ifstream ifs(entry.path(), std::ios::binary);
        if (!ifs) continue;
        nlohmann::json obj = nlohmann::json::parse(ifs, nullptr, false);
        if (obj.is_discarded()) continue;

        InstallTraceRecord rec;
        if (parseTraceRecordJson(obj, rec)) {
            out.push_back(std::move(rec.summary));
        }
    }

    std::sort(out.begin(), out.end(), [](const InstallTraceSummary& a, const InstallTraceSummary& b) {
        return a.createdAt > b.createdAt;
    });
    return out;
}

bool AppUninstallerMonitor::findTraceForApp(const InstalledAppItem& app, InstallTraceRecord& outRecord) {
    const fs::path dir(getTraceDirectory());
    std::error_code ec;
    if (!fs::is_directory(dir, ec)) return false;

    // Fast path: direct filename match by sanitized app.id
    const std::string expectedFile = AppUninstallerEngine::sanitizeFilenameComponent(app.id) + ".json";
    const fs::path direct = dir / WinUtils::utf8ToWstring(expectedFile);
    if (fs::is_regular_file(direct, ec)) {
        std::ifstream ifs(direct, std::ios::binary);
        if (ifs) {
            nlohmann::json obj = nlohmann::json::parse(ifs, nullptr, false);
            if (!obj.is_discarded() && parseTraceRecordJson(obj, outRecord)) {
                return true;
            }
        }
    }

    // Fallback: match by appId, installLocation, or exact name+publisher
    const std::wstring targetLocNorm = normalizeCmp(AppUninstallerEngine::inferInstallDirectory(app));
    const std::wstring targetNameLow = toLowerW(WinUtils::utf8ToWstring(app.name));
    for (const auto& entry : fs::directory_iterator(dir, fs::directory_options::skip_permission_denied, ec)) {
        if (ec) break;
        if (!entry.is_regular_file(ec) || toLowerW(entry.path().extension().wstring()) != L".json") continue;
        std::ifstream ifs(entry.path(), std::ios::binary);
        if (!ifs) continue;
        nlohmann::json obj = nlohmann::json::parse(ifs, nullptr, false);
        if (obj.is_discarded()) continue;
        InstallTraceRecord rec;
        if (!parseTraceRecordJson(obj, rec)) continue;
        if (!rec.summary.appId.empty() && rec.summary.appId == app.id) {
            outRecord = std::move(rec);
            return true;
        }
        if (!targetLocNorm.empty() && !rec.summary.installLocation.empty() &&
            normalizeCmp(WinUtils::utf8ToWstring(rec.summary.installLocation)) == targetLocNorm) {
            outRecord = std::move(rec);
            return true;
        }
        if (!targetNameLow.empty() && targetNameLow.size() >= 3 &&
            toLowerW(WinUtils::utf8ToWstring(rec.summary.appName)) == targetNameLow &&
            !rec.summary.publisher.empty() && rec.summary.publisher == app.publisher) {
            outRecord = std::move(rec);
            return true;
        }
    }
    return false;
}

bool AppUninstallerMonitor::deleteTrace(const std::string& traceId, std::string& outError) {
    if (traceId.empty()) {
        outError = "Empty trace ID";
        return false;
    }
    const std::string safeName = AppUninstallerEngine::sanitizeFilenameComponent(traceId);
    const fs::path target = fs::path(getTraceDirectory()) / WinUtils::utf8ToWstring(safeName + ".json");
    std::error_code ec;
    if (!fs::exists(target, ec)) return true;
    if (!fs::remove(target, ec) || ec) {
        outError = ec ? ec.message() : "Failed to delete trace file";
        return false;
    }
    return true;
}

bool AppUninstallerMonitor::openTracesFolder(std::string& outError) {
    const std::wstring dir = getTraceDirectory();
    std::error_code ec;
    fs::create_directories(dir, ec);
    if (ec) {
        outError = ec.message();
        return false;
    }
    ShellExecuteW(nullptr, L"open", dir.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
    return true;
}

// ─────────────────────────────────────────────────────────────────────────────
// JSON Serialization
// ─────────────────────────────────────────────────────────────────────────────

std::string AppUninstallerMonitor::extractSafeHttpUrl(std::string_view rawUrl) {
    size_t start = 0;
    while (start < rawUrl.size() && (rawUrl[start] == ' ' || rawUrl[start] == '\t' || rawUrl[start] == '\r' || rawUrl[start] == '\n')) {
        ++start;
    }
    size_t end = rawUrl.size();
    while (end > start && (rawUrl[end - 1] == ' ' || rawUrl[end - 1] == '\t' || rawUrl[end - 1] == '\r' || rawUrl[end - 1] == '\n')) {
        --end;
    }
    std::string_view trimmed = rawUrl.substr(start, end - start);
    if (trimmed.empty() || trimmed.size() > 2048) return {};
    for (unsigned char ch : trimmed) {
        if (ch <= 0x20 || ch == 0x7f) return {};
    }

    auto startsWithCaseInsensitive = [](std::string_view hay, std::string_view prefix) {
        if (hay.size() < prefix.size()) return false;
        for (size_t i = 0; i < prefix.size(); ++i) {
            if (static_cast<char>(std::tolower(static_cast<unsigned char>(hay[i]))) != prefix[i]) return false;
        }
        return true;
    };

    size_t schemeEnd = 0;
    if (startsWithCaseInsensitive(trimmed, "https://")) {
        schemeEnd = 8;
    } else if (startsWithCaseInsensitive(trimmed, "http://")) {
        schemeEnd = 7;
    } else {
        return {};
    }

    const size_t authEnd = trimmed.find_first_of("/?#", schemeEnd);
    const std::string_view authority = (authEnd == std::string_view::npos)
        ? trimmed.substr(schemeEnd)
        : trimmed.substr(schemeEnd, authEnd - schemeEnd);
    if (authority.empty()) return {};

    // Strip embedded user:pass@ credentials so secrets are never persisted in trace files.
    const size_t atPos = authority.rfind('@');
    const std::string_view hostPort = (atPos == std::string_view::npos) ? authority : authority.substr(atPos + 1);
    if (hostPort.empty()) return {};

    std::string out;
    out.reserve(trimmed.size());
    out.append(trimmed.substr(0, schemeEnd));
    std::transform(out.begin(), out.end(), out.begin(), [](unsigned char c) {
        return static_cast<char>(std::tolower(c));
    });
    out.append(hostPort);
    if (authEnd != std::string_view::npos) {
        out.append(trimmed.substr(authEnd));
    }
    return out;
}

std::string AppUninstallerMonitor::extractUrlDomain(std::string_view safeUrl) {
    const std::string normalized = extractSafeHttpUrl(safeUrl);
    if (normalized.empty()) return {};
    const size_t schemePos = normalized.find("://");
    if (schemePos == std::string::npos) return {};
    const size_t hostStart = schemePos + 3;
    const size_t authEnd = normalized.find_first_of("/?#", hostStart);
    const std::string_view authority = (authEnd == std::string::npos)
        ? std::string_view(normalized).substr(hostStart)
        : std::string_view(normalized).substr(hostStart, authEnd - hostStart);
    if (authority.empty()) return {};

    std::string_view host = authority;
    if (host.front() == '[') {
        const size_t closeBracket = host.find(']');
        if (closeBracket == std::string_view::npos) return {};
        host = host.substr(1, closeBracket - 1);
    } else {
        const size_t colon = host.rfind(':');
        if (colon != std::string_view::npos) host = host.substr(0, colon);
    }
    if (host.empty() || host.size() > 128) return {};

    std::string out(host);
    std::transform(out.begin(), out.end(), out.begin(), [](unsigned char c) {
        return static_cast<char>(std::tolower(c));
    });
    return out;
}

nlohmann::json AppUninstallerMonitor::summaryToJson(const InstallTraceSummary& s) {
    nlohmann::json obj = {
        {"traceId", s.traceId},
        {"appId", s.appId},
        {"appName", s.appName},
        {"publisher", s.publisher},
        {"installLocation", s.installLocation},
        {"installerPath", s.installerPath},
        {"createdAt", s.createdAt},
        {"durationMs", s.durationMs},
        {"itemCount", s.itemCount},
        {"overflowed", s.overflowed},
    };
    if (!s.sourceType.empty()) obj["sourceType"] = s.sourceType;
    if (!s.sourceUrl.empty()) obj["sourceUrl"] = s.sourceUrl;
    if (!s.sourcePageUrl.empty()) obj["sourcePageUrl"] = s.sourcePageUrl;
    if (!s.sourceDomain.empty()) obj["sourceDomain"] = s.sourceDomain;
    if (!s.sourceBrowser.empty()) obj["sourceBrowser"] = s.sourceBrowser;
    if (s.downloadTaskId > 0) obj["downloadTaskId"] = s.downloadTaskId;
    return obj;
}

nlohmann::json AppUninstallerMonitor::stateToJson(const InstallMonitorState& st) {
    return {
        {"status", st.status},
        {"installerPath", st.installerPath},
        {"installerName", st.installerName},
        {"elapsedMs", st.elapsedMs},
        {"rawEventCount", st.rawEventCount},
        {"watchCount", st.watchCount},
        {"overflowed", st.overflowed},
        {"hasSavedTrace", st.hasSavedTrace},
        {"savedTrace", st.hasSavedTrace ? summaryToJson(st.savedTrace) : nlohmann::json(nullptr)},
        {"error", st.error},
    };
}

bool AppUninstallerMonitor::buildTraceRecordJson(const InstallTraceRecord& record, nlohmann::json& outJson) {
    nlohmann::json arr = nlohmann::json::array();
    for (const auto& item : record.items) {
        arr.push_back(AppUninstallerEngine::leftoverToJson(item));
    }
    outJson = {
        {"version", 1},
        {"traceId", record.summary.traceId},
        {"appId", record.summary.appId},
        {"appName", record.summary.appName},
        {"publisher", record.summary.publisher},
        {"installLocation", record.summary.installLocation},
        {"installerPath", record.summary.installerPath},
        {"createdAt", record.summary.createdAt},
        {"durationMs", record.summary.durationMs},
        {"itemCount", record.items.size()},
        {"overflowed", record.summary.overflowed},
        {"items", std::move(arr)},
    };
    if (!record.summary.sourceType.empty()) outJson["sourceType"] = record.summary.sourceType;
    if (!record.summary.sourceUrl.empty()) outJson["sourceUrl"] = record.summary.sourceUrl;
    if (!record.summary.sourcePageUrl.empty()) outJson["sourcePageUrl"] = record.summary.sourcePageUrl;
    if (!record.summary.sourceDomain.empty()) outJson["sourceDomain"] = record.summary.sourceDomain;
    if (!record.summary.sourceBrowser.empty()) outJson["sourceBrowser"] = record.summary.sourceBrowser;
    if (record.summary.downloadTaskId > 0) outJson["downloadTaskId"] = record.summary.downloadTaskId;
    return true;
}

bool AppUninstallerMonitor::parseTraceRecordJson(const nlohmann::json& obj, InstallTraceRecord& outRecord) {
    if (!obj.is_object()) return false;
    outRecord = {};
    outRecord.summary.traceId = obj.value("traceId", std::string{});
    outRecord.summary.appId = obj.value("appId", std::string{});
    outRecord.summary.appName = obj.value("appName", std::string{});
    outRecord.summary.publisher = obj.value("publisher", std::string{});
    outRecord.summary.installLocation = obj.value("installLocation", std::string{});
    outRecord.summary.installerPath = obj.value("installerPath", std::string{});
    outRecord.summary.createdAt = obj.value("createdAt", std::string{});
    outRecord.summary.durationMs = obj.value("durationMs", uint64_t{0});
    outRecord.summary.overflowed = obj.value("overflowed", false);
    outRecord.summary.sourceType = obj.value("sourceType", std::string{});
    outRecord.summary.sourceUrl = extractSafeHttpUrl(obj.value("sourceUrl", std::string{}));
    outRecord.summary.sourcePageUrl = extractSafeHttpUrl(obj.value("sourcePageUrl", std::string{}));
    outRecord.summary.sourceDomain = obj.value("sourceDomain", std::string{});
    if (outRecord.summary.sourceDomain.empty()) {
        outRecord.summary.sourceDomain = extractUrlDomain(
            !outRecord.summary.sourcePageUrl.empty() ? outRecord.summary.sourcePageUrl : outRecord.summary.sourceUrl);
    }
    outRecord.summary.sourceBrowser = obj.value("sourceBrowser", std::string{});
    outRecord.summary.downloadTaskId = obj.value("downloadTaskId", uint64_t{0});
    if (obj.contains("items") && obj["items"].is_array()) {
        for (const auto& raw : obj["items"]) {
            LeftoverItem item;
            if (AppUninstallerEngine::leftoverFromJson(raw, item)) {
                outRecord.items.push_back(std::move(item));
            }
        }
    }
    outRecord.summary.itemCount = static_cast<uint32_t>(
        obj.value("itemCount", static_cast<size_t>(outRecord.items.size())));
    return !outRecord.summary.traceId.empty();
}

// ─────────────────────────────────────────────────────────────────────────────
// Pure Testable Core Functions
// ─────────────────────────────────────────────────────────────────────────────

bool AppUninstallerMonitor::isNoisePath(std::wstring_view absPath) {
    if (absPath.empty()) return true;
    const std::wstring norm = normalizeCmp(absPath);
    if (norm.size() < 4) return true;

    // Self & OS volume metadata
    static const wchar_t* kSubstrings[] = {
        L"\\$recycle.bin\\",
        L"\\system volume information\\",
        L"\\uninstaller_traces\\",
        L"\\uninstaller_backups\\",
        L"\\fuyukit\\",
        L"\\tools3000\\",
        L"\\appdata\\local\\temp\\",
        L"\\windows\\temp\\",
        L"\\windows\\prefetch\\",
        L"\\windows\\softwaredistribution\\",
        L"\\windows\\winsxs\\",
        L"\\windows\\servicing\\",
        L"\\windows\\installer\\",
        L"\\google\\chrome\\user data\\",
        L"\\microsoft\\edge\\user data\\",
        L"\\mozilla\\firefox\\profiles\\",
        L"\\code cache\\",
        L"\\gpucache\\",
        L"\\shadercache\\",
        L"\\dxcache\\",
        L"\\crashpad\\",
        L"\\webcache\\",
        L"\\inetcache\\",
        L"\\antigravity\\",
        L"\\.git\\",
        L"\\node_modules\\",
        L"\\__pycache__\\",
    };
    const std::wstring padded = norm + L"\\";
    for (const wchar_t* sub : kSubstrings) {
        if (padded.find(sub) != std::wstring::npos) return true;
    }

    // Transient temp/log/lock extensions
    static const wchar_t* kNoiseExts[] = {
        L".tmp", L".etl", L".evtx", L".lock", L".wal", L".shm", L".ldb",
        L".log", L".chk", L".jfm", L".pf",
    };
    const size_t dot = norm.find_last_of(L'.');
    const size_t slash = norm.find_last_of(L'\\');
    if (dot != std::wstring::npos && (slash == std::wstring::npos || dot > slash)) {
        const std::wstring_view ext(norm.data() + dot, norm.size() - dot);
        for (const wchar_t* ne : kNoiseExts) {
            if (ext == ne) return true;
        }
    }

    // Exact system swap/hibernation files at drive root
    if (norm.size() >= 3 && norm[1] == L':' && norm[2] == L'\\') {
        const std::wstring_view rest(norm.data() + 3, norm.size() - 3);
        if (rest == L"pagefile.sys" || rest == L"hiberfil.sys" || rest == L"swapfile.sys" ||
            rest == L"dumpstack.log.tmp" || rest == L"$recycle.bin" ||
            rest == L"system volume information") {
            return true;
        }
    }
    return false;
}

bool AppUninstallerMonitor::isNoiseRegistryKey(std::wstring_view fullKeyPath) {
    if (fullKeyPath.empty()) return true;
    const std::wstring low = toLowerW(fullKeyPath);
    if (low.find(L"fuyukit") != std::wstring::npos || low.find(L"tools3000") != std::wstring::npos) {
        return true;
    }
    static const wchar_t* kNoisePrefixes[] = {
        L"hkcu\\software\\microsoft\\windows\\currentversion\\explorer\\",
        L"hkcu\\software\\microsoft\\windows\\currentversion\\notifications\\",
        L"hkcu\\software\\microsoft\\windows\\currentversion\\cloudstore\\",
        L"hkcu\\software\\microsoft\\windows\\currentversion\\pushnotifications\\",
        L"hkcu\\software\\classes\\local settings\\",
        L"hkcu\\software\\google\\chrome\\",
        L"hkcu\\software\\microsoft\\edge\\",
        L"hklm\\software\\microsoft\\windows\\currentversion\\component based servicing\\",
        L"hklm\\software\\microsoft\\windows defender\\",
        L"hklm\\software\\microsoft\\windows\\currentversion\\windowsupdate\\",
    };
    for (const wchar_t* p : kNoisePrefixes) {
        if (low.rfind(p, 0) == 0) return true;
    }
    return false;
}

std::vector<std::wstring> AppUninstallerMonitor::collapseTrackedPaths(
    const std::vector<std::wstring>& rawPaths,
    size_t maxResults) {
    struct Entry {
        std::wstring orig;
        std::wstring norm;
    };
    std::vector<Entry> items;
    items.reserve(rawPaths.size());
    std::unordered_set<std::wstring> seen;

    for (const auto& p : rawPaths) {
        if (p.empty() || isNoisePath(p) || AppUninstallerEngine::isProtectedPath(p)) continue;
        std::wstring norm = normalizeCmp(p);
        if (norm.size() < 4 || !seen.insert(norm).second) continue;
        items.push_back({p, std::move(norm)});
    }

    std::sort(items.begin(), items.end(), [](const Entry& a, const Entry& b) {
        if (a.norm != b.norm) return a.norm < b.norm;
        return a.orig < b.orig;
    });

    std::vector<std::wstring> keptOrig;
    std::vector<std::wstring> keptNorm;
    for (auto& e : items) {
        bool coveredByParent = false;
        for (const auto& kn : keptNorm) {
            if (e.norm.size() > kn.size() &&
                e.norm.compare(0, kn.size(), kn) == 0 &&
                e.norm[kn.size()] == L'\\') {
                coveredByParent = true;
                break;
            }
        }
        if (!coveredByParent) {
            keptNorm.push_back(std::move(e.norm));
            keptOrig.push_back(std::move(e.orig));
            if (keptOrig.size() >= maxResults) break;
        }
    }
    return keptOrig;
}

std::vector<std::string> AppUninstallerMonitor::diffSnapshotStrings(
    const std::vector<std::string>& before,
    const std::vector<std::string>& after) {
    std::unordered_set<std::string> beforeSet(before.begin(), before.end());
    std::unordered_set<std::string> emitted;
    std::vector<std::string> added;
    for (const auto& item : after) {
        if (!beforeSet.count(item) && emitted.insert(item).second) {
            added.push_back(item);
        }
    }
    return added;
}

std::vector<RegValueSnapshotEntry> AppUninstallerMonitor::diffSnapshotValues(
    const std::vector<RegValueSnapshotEntry>& before,
    const std::vector<RegValueSnapshotEntry>& after) {
    auto makeKey = [](const RegValueSnapshotEntry& e) {
        return e.registryView + "|" + e.fullKey + "|" + e.valueName;
    };
    std::unordered_set<std::string> beforeSet;
    beforeSet.reserve(before.size());
    for (const auto& b : before) beforeSet.insert(makeKey(b));

    std::unordered_set<std::string> emitted;
    std::vector<RegValueSnapshotEntry> added;
    for (const auto& a : after) {
        const std::string k = makeKey(a);
        if (!beforeSet.count(k) && emitted.insert(k).second) {
            added.push_back(a);
        }
    }
    return added;
}

int AppUninstallerMonitor::pickBestNewAppIndex(
    const std::vector<InstalledAppItem>& newApps,
    std::wstring_view installerStem,
    const std::vector<std::wstring>& trackedPaths) {
    if (newApps.empty()) return -1;
    if (newApps.size() == 1) return 0;

    const std::wstring stemLow = toLowerW(installerStem);
    int bestIdx = 0;
    int bestScore = -10000;

    for (size_t i = 0; i < newApps.size(); ++i) {
        const auto& a = newApps[i];
        int score = 0;
        if (!a.isSystemComponent) score += 20;
        if (!a.isUpdate) score += 15;
        if (!a.installLocation.empty()) {
            const std::wstring locNorm = normalizeCmp(WinUtils::utf8ToWstring(a.installLocation));
            for (const auto& tp : trackedPaths) {
                const std::wstring tpNorm = normalizeCmp(tp);
                if (tpNorm == locNorm ||
                    (tpNorm.size() > locNorm.size() && tpNorm.compare(0, locNorm.size(), locNorm) == 0 && tpNorm[locNorm.size()] == L'\\')) {
                    score += 50;
                    break;
                }
            }
        }
        const std::wstring nameLow = toLowerW(WinUtils::utf8ToWstring(a.name));
        if (!stemLow.empty() && stemLow.size() >= 3) {
            if (stemLow.find(nameLow) != std::wstring::npos || nameLow.find(stemLow) != std::wstring::npos) {
                score += 25;
            }
        }
        if (score > bestScore) {
            bestScore = score;
            bestIdx = static_cast<int>(i);
        }
    }
    return bestIdx;
}

std::string AppUninstallerMonitor::classifyTrackedFileCategory(
    std::wstring_view absPath,
    std::wstring_view installLocationNorm) {
    const std::wstring norm = normalizeCmp(absPath);
    if (!installLocationNorm.empty() &&
        (norm == installLocationNorm ||
         (norm.size() > installLocationNorm.size() &&
          norm.compare(0, installLocationNorm.size(), installLocationNorm) == 0 &&
          norm[installLocationNorm.size()] == L'\\'))) {
        return "install_dir";
    }
    if (norm.find(L"\\appdata\\roaming\\") != std::wstring::npos) return "appdata_roaming";
    if (norm.find(L"\\appdata\\locallow\\") != std::wstring::npos) return "appdata_locallow";
    if (norm.find(L"\\appdata\\local\\temp\\") != std::wstring::npos) return "temp";
    if (norm.find(L"\\appdata\\local\\") != std::wstring::npos) return "appdata_local";
    if (norm.find(L"\\programdata\\") != std::wstring::npos) return "program_data";
    if (norm.find(L"\\start menu\\programs\\") != std::wstring::npos ||
        norm.find(L"\\desktop\\") != std::wstring::npos ||
        (norm.size() >= 4 && norm.compare(norm.size() - 4, 4, L".lnk") == 0)) {
        return "shortcuts";
    }
    if (norm.find(L"\\documents\\") != std::wstring::npos ||
        norm.find(L"\\saved games\\") != std::wstring::npos) {
        return "user_data";
    }
    if (norm.find(L"\\program files") != std::wstring::npos) return "program_files";
    return "install_dir";
}

}  // namespace tools3000::core
