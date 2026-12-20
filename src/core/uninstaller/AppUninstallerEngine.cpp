// ─────────────────────────────────────────────────────────────────────────────
// AppUninstallerEngine.cpp — 软件卸载核心引擎实现 (枚举 / 纯函数 / 卸载 / 导出)
// ─────────────────────────────────────────────────────────────────────────────

#include "core/uninstaller/AppUninstallerEngine.h"
#include "core/uninstaller/AppUninstallerMonitor.h"

#include "core/logger/Logger.h"
#include "core/utils/WinUtils.h"

#include <windows.h>
#include <shellapi.h>
#include <shlobj.h>
#include <tlhelp32.h>

#include <winrt/Windows.ApplicationModel.h>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Foundation.Collections.h>
#include <winrt/Windows.Management.Deployment.h>
#include <winrt/Windows.Storage.h>
#include <winrt/base.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cwctype>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <mutex>
#include <set>
#include <sstream>
#include <unordered_map>
#include <unordered_set>

namespace fs = std::filesystem;

namespace tools3000::core {

namespace {

constexpr const wchar_t* kUninstallKeyPath =
    L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\Uninstall";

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
    for (wchar_t ch : s) {
        out.push_back(static_cast<wchar_t>(std::towlower(ch)));
    }
    return out;
}

std::string toLowerAscii(std::string_view s) {
    std::string out;
    out.reserve(s.size());
    for (unsigned char ch : s) {
        out.push_back(static_cast<char>(std::tolower(ch)));
    }
    return out;
}

std::wstring normalizePathForCompare(std::wstring_view raw) {
    std::wstring s = trimW(raw);
    if (s.size() >= 2 && s.front() == L'"' && s.back() == L'"') {
        s = trimW(s.substr(1, s.size() - 2));
    }
    std::replace(s.begin(), s.end(), L'/', L'\\');
    // Collapse duplicate backslashes except leading UNC prefix
    std::wstring collapsed;
    collapsed.reserve(s.size());
    for (size_t i = 0; i < s.size(); ++i) {
        if (s[i] == L'\\' && i > 0 && s[i - 1] == L'\\' && !(i == 1)) {
            continue;
        }
        collapsed.push_back(static_cast<wchar_t>(std::towlower(s[i])));
    }
    while (collapsed.size() > 3 && collapsed.back() == L'\\') {
        collapsed.pop_back();
    }
    return collapsed;
}

std::wstring expandEnvW(const std::wstring& input) {
    if (input.find(L'%') == std::wstring::npos) return input;
    DWORD needed = ExpandEnvironmentStringsW(input.c_str(), nullptr, 0);
    if (needed == 0 || needed > 32768) return input;
    std::wstring buf(needed, L'\0');
    DWORD written = ExpandEnvironmentStringsW(input.c_str(), buf.data(), needed);
    if (written == 0 || written > needed) return input;
    if (!buf.empty() && buf.back() == L'\0') buf.pop_back();
    return buf;
}

bool readRegString(HKEY hKey, const wchar_t* valueName, std::wstring& out) {
    DWORD type = 0;
    DWORD bytes = 0;
    if (RegQueryValueExW(hKey, valueName, nullptr, &type, nullptr, &bytes) != ERROR_SUCCESS) {
        return false;
    }
    if ((type != REG_SZ && type != REG_EXPAND_SZ) || bytes < sizeof(wchar_t)) {
        return false;
    }
    std::wstring buf(bytes / sizeof(wchar_t) + 1, L'\0');
    if (RegQueryValueExW(hKey, valueName, nullptr, &type, reinterpret_cast<LPBYTE>(buf.data()), &bytes) != ERROR_SUCCESS) {
        return false;
    }
    while (!buf.empty() && buf.back() == L'\0') buf.pop_back();
    out = (type == REG_EXPAND_SZ) ? expandEnvW(buf) : std::move(buf);
    out = trimW(out);
    return !out.empty();
}

bool readRegDword(HKEY hKey, const wchar_t* valueName, DWORD& out) {
    DWORD type = 0;
    DWORD bytes = sizeof(DWORD);
    DWORD val = 0;
    if (RegQueryValueExW(hKey, valueName, nullptr, &type, reinterpret_cast<LPBYTE>(&val), &bytes) != ERROR_SUCCESS) {
        return false;
    }
    if (type != REG_DWORD || bytes != sizeof(DWORD)) return false;
    out = val;
    return true;
}

std::wstring getKnownFolderW(REFKNOWNFOLDERID id) {
    PWSTR raw = nullptr;
    if (FAILED(SHGetKnownFolderPath(id, 0, nullptr, &raw)) || !raw) return {};
    std::wstring result(raw);
    CoTaskMemFree(raw);
    return result;
}

std::vector<std::wstring> collectProtectedRoots() {
    std::vector<std::wstring> roots;
    auto push = [&roots](std::wstring p) {
        if (!p.empty()) roots.push_back(normalizePathForCompare(p));
    };
    const std::wstring winDir = expandEnvW(L"%SystemRoot%");
    const std::wstring pf = getKnownFolderW(FOLDERID_ProgramFiles);
    const std::wstring pf86 = getKnownFolderW(FOLDERID_ProgramFilesX86);
    const std::wstring pfCommon = getKnownFolderW(FOLDERID_ProgramFilesCommon);
    const std::wstring pfCommon86 = getKnownFolderW(FOLDERID_ProgramFilesCommonX86);
    const std::wstring progData = getKnownFolderW(FOLDERID_ProgramData);
    const std::wstring userProfile = getKnownFolderW(FOLDERID_Profile);
    const std::wstring roaming = getKnownFolderW(FOLDERID_RoamingAppData);
    const std::wstring local = getKnownFolderW(FOLDERID_LocalAppData);
    const std::wstring localLow = getKnownFolderW(FOLDERID_LocalAppDataLow);
    const std::wstring desktop = getKnownFolderW(FOLDERID_Desktop);
    const std::wstring publicDesktop = getKnownFolderW(FOLDERID_PublicDesktop);
    const std::wstring startMenu = getKnownFolderW(FOLDERID_Programs);
    const std::wstring commonStartMenu = getKnownFolderW(FOLDERID_CommonPrograms);
    const std::wstring temp = expandEnvW(L"%TEMP%");

    push(winDir);
    push(winDir + L"\\system32");
    push(winDir + L"\\syswow64");
    push(winDir + L"\\winsxs");
    push(pf);
    push(pf86);
    push(pfCommon);
    push(pfCommon86);
    push(progData);
    push(userProfile);
    push(userProfile + L"\\appdata");
    push(roaming);
    push(local);
    push(localLow);
    push(local + L"\\packages");
    push(local + L"\\microsoft");
    push(roaming + L"\\microsoft");
    push(progData + L"\\microsoft");
    push(pf + L"\\windowsapps");
    push(pf + L"\\microsoft");
    push(pf86 + L"\\microsoft");
    push(desktop);
    push(publicDesktop);
    push(startMenu);
    push(commonStartMenu);
    push(temp);
    push(L"c:\\users");
    push(L"c:\\program files");
    push(L"c:\\program files (x86)");
    push(L"c:\\programdata");
    push(L"c:\\windows");

    std::error_code ec;
    const auto exeDir = WinUtils::getExeDirectory();
    if (!exeDir.empty()) push(exeDir.wstring());
    const auto appDataDir = WinUtils::getAppDataDirectory();
    if (!appDataDir.empty()) push(appDataDir.wstring());
    (void)ec;
    return roots;
}

std::wstring stripQuotesW(std::wstring_view s) {
    std::wstring t = trimW(s);
    if (t.size() >= 2 && t.front() == L'"' && t.back() == L'"') {
        return trimW(t.substr(1, t.size() - 2));
    }
    return t;
}

bool containsTokenBoundary(std::wstring_view haystack, std::wstring_view needle) {
    if (needle.empty() || needle.size() > haystack.size()) return false;
    size_t pos = 0;
    while ((pos = haystack.find(needle, pos)) != std::wstring_view::npos) {
        const bool leftOk = (pos == 0) || !std::iswalnum(haystack[pos - 1]);
        const size_t end = pos + needle.size();
        const bool rightOk = (end == haystack.size()) || !std::iswalnum(haystack[end]);
        if (leftOk && rightOk) return true;
        ++pos;
    }
    return false;
}

std::string buildAcronymAscii(std::string_view text) {
    std::string out;
    bool nextStart = true;
    for (unsigned char ch : text) {
        if (std::isalnum(ch)) {
            if (nextStart) {
                out.push_back(static_cast<char>(std::tolower(ch)));
                nextStart = false;
            }
        } else {
            nextStart = true;
        }
    }
    return out;
}

std::string urlEncodeUtf8(std::string_view raw) {
    static constexpr char kHex[] = "0123456789ABCDEF";
    std::string out;
    out.reserve(raw.size() * 2);
    for (unsigned char ch : raw) {
        if ((ch >= 'A' && ch <= 'Z') || (ch >= 'a' && ch <= 'z') ||
            (ch >= '0' && ch <= '9') || ch == '-' || ch == '_' || ch == '.' || ch == '~') {
            out.push_back(static_cast<char>(ch));
        } else if (ch == ' ') {
            out.push_back('+');
        } else {
            out.push_back('%');
            out.push_back(kHex[(ch >> 4) & 0x0F]);
            out.push_back(kHex[ch & 0x0F]);
        }
    }
    return out;
}

uint64_t computeDirectorySizeBounded(const fs::path& dir, uint32_t maxEntries = 250000) {
    std::error_code ec;
    if (!fs::exists(dir, ec) || !fs::is_directory(dir, ec)) return 0;
    uint64_t total = 0;
    uint32_t seen = 0;
    const auto opts = fs::directory_options::skip_permission_denied;
    for (fs::recursive_directory_iterator it(dir, opts, ec), end; it != end; it.increment(ec)) {
        if (ec) {
            ec.clear();
            continue;
        }
        if (++seen > maxEntries) break;
        std::error_code symEc;
        if (it->is_symlink(symEc)) {
            it.disable_recursion_pending();
            continue;
        }
        const DWORD attrs = GetFileAttributesW(it->path().c_str());
        if (attrs != INVALID_FILE_ATTRIBUTES && (attrs & FILE_ATTRIBUTE_REPARSE_POINT)) {
            it.disable_recursion_pending();
            continue;
        }
        std::error_code fileEc;
        if (it->is_regular_file(fileEc)) {
            const auto sz = it->file_size(fileEc);
            if (!fileEc) total += static_cast<uint64_t>(sz);
        }
    }
    return total;
}

std::string sanitizeForJsonUtf8(const std::wstring& w) {
    return WinUtils::wstringToUtf8(w);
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
    std::vector<DWORD> result;
    if (parentPids.empty()) return result;
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) return result;
    PROCESSENTRY32W pe{};
    pe.dwSize = sizeof(pe);
    if (Process32FirstW(snap, &pe)) {
        do {
            if (parentPids.count(pe.th32ParentProcessID) && !parentPids.count(pe.th32ProcessID)) {
                result.push_back(pe.th32ProcessID);
            }
        } while (Process32NextW(snap, &pe));
    }
    CloseHandle(snap);
    return result;
}

std::string normalizeArchFromMachine(uint16_t arch) {
    // WinRT ProcessorArchitecture values: X86=0, Arm=5, X64=9, Neutral=11, Arm64=12
    switch (arch) {
        case 0: return "x86";
        case 9: return "x64";
        case 11: return "neutral";
        case 12: return "arm64";
        default: return "";
    }
}

std::string resolveEffectiveIconPath(const InstalledAppItem& app) {
    if (!app.displayIcon.empty()) {
        std::wstring stripped = AppUninstallerEngine::stripIconLocation(
            WinUtils::utf8ToWstring(app.displayIcon));
        if (!stripped.empty()) {
            std::error_code ec;
            if (fs::exists(stripped, ec)) {
                return WinUtils::wstringToUtf8(stripped);
            }
            return app.displayIcon;
        }
    }
    if (!app.uninstallString.empty()) {
        auto cmd = AppUninstallerEngine::normalizeUninstallCommand(
            WinUtils::utf8ToWstring(app.uninstallString));
        if (cmd.valid && !cmd.isMsiExec && !cmd.exePath.empty()) {
            std::error_code ec;
            if (fs::exists(cmd.exePath, ec)) {
                return WinUtils::wstringToUtf8(cmd.exePath);
            }
        }
    }
    if (!app.installLocation.empty()) {
        std::error_code ec;
        fs::path loc(WinUtils::utf8ToWstring(app.installLocation));
        if (fs::is_directory(loc, ec)) {
            std::string appNameLower = toLowerAscii(app.name);
            std::string bestExe;
            int scanned = 0;
            for (const auto& entry : fs::directory_iterator(loc, fs::directory_options::skip_permission_denied, ec)) {
                if (ec || ++scanned > 40) break;
                if (!entry.is_regular_file(ec)) continue;
                auto ext = toLowerW(entry.path().extension().wstring());
                if (ext != L".exe") continue;
                auto stem = toLowerW(entry.path().stem().wstring());
                if (stem.find(L"unins") != std::wstring::npos || stem.find(L"setup") != std::wstring::npos) {
                    continue;
                }
                const std::string stemUtf8 = toLowerAscii(WinUtils::wstringToUtf8(stem));
                if (!appNameLower.empty() &&
                    (appNameLower.find(stemUtf8) != std::string::npos || stemUtf8.find(appNameLower) != std::string::npos)) {
                    return WinUtils::pathToUtf8(entry.path());
                }
                if (bestExe.empty()) bestExe = WinUtils::pathToUtf8(entry.path());
            }
            if (!bestExe.empty()) return bestExe;
        }
    }
    return {};
}

std::string formatFileTimeAsDate(const FILETIME& ftUtc) {
    if (ftUtc.dwLowDateTime == 0 && ftUtc.dwHighDateTime == 0) return {};
    FILETIME ftLocal{};
    SYSTEMTIME st{};
    if (!FileTimeToLocalFileTime(&ftUtc, &ftLocal) || !FileTimeToSystemTime(&ftLocal, &st)) {
        return {};
    }
    if (st.wYear < 1995 || st.wYear > 2100 || st.wMonth < 1 || st.wMonth > 12 || st.wDay < 1 || st.wDay > 31) {
        return {};
    }
    std::ostringstream oss;
    oss << std::setw(4) << std::setfill('0') << st.wYear << '-'
        << std::setw(2) << std::setfill('0') << st.wMonth << '-'
        << std::setw(2) << std::setfill('0') << st.wDay;
    return oss.str();
}

int64_t fileTimeToUnixMs(const FILETIME& ftUtc) {
    if (ftUtc.dwLowDateTime == 0 && ftUtc.dwHighDateTime == 0) return 0;
    ULARGE_INTEGER uli{};
    uli.LowPart = ftUtc.dwLowDateTime;
    uli.HighPart = ftUtc.dwHighDateTime;
    constexpr uint64_t kEpochDiff100ns = 116444736000000000ULL;
    if (uli.QuadPart < kEpochDiff100ns) return 0;
    return static_cast<int64_t>((uli.QuadPart - kEpochDiff100ns) / 10000ULL);
}

std::string queryKeyLastWriteDate(HKEY hKey, int64_t& outUnixMs) {
    outUnixMs = 0;
    FILETIME ft{};
    if (RegQueryInfoKeyW(hKey, nullptr, nullptr, nullptr, nullptr, nullptr,
                         nullptr, nullptr, nullptr, nullptr, nullptr, &ft) != ERROR_SUCCESS) {
        return {};
    }
    const std::string dateStr = formatFileTimeAsDate(ft);
    if (!dateStr.empty()) {
        outUnixMs = fileTimeToUnixMs(ft);
    }
    return dateStr;
}

std::string queryPathCreationDate(const std::wstring& pathW, int64_t& outUnixMs) {
    outUnixMs = 0;
    if (pathW.empty()) return {};
    WIN32_FILE_ATTRIBUTE_DATA data{};
    if (!GetFileAttributesExW(pathW.c_str(), GetFileExInfoStandard, &data)) {
        return {};
    }
    const std::string dateStr = formatFileTimeAsDate(data.ftCreationTime);
    if (!dateStr.empty()) {
        outUnixMs = fileTimeToUnixMs(data.ftCreationTime);
    }
    return dateStr;
}

}  // namespace

// ─────────────────────────────────────────────────────────────────────────────
// Singleton & Cache
// ─────────────────────────────────────────────────────────────────────────────

AppUninstallerEngine& AppUninstallerEngine::instance() {
    static AppUninstallerEngine inst;
    return inst;
}

void AppUninstallerEngine::invalidateCache() {
    std::lock_guard<std::mutex> lock(m_cacheMutex);
    m_cachedApps.clear();
}

bool AppUninstallerEngine::findAppById(const std::string& appId, InstalledAppItem& outItem) {
    if (appId.empty()) return false;
    {
        std::lock_guard<std::mutex> lock(m_cacheMutex);
        for (const auto& item : m_cachedApps) {
            if (item.id == appId) {
                outItem = item;
                return true;
            }
        }
    }
    auto refreshed = enumerateApps(true, true);
    for (const auto& item : refreshed) {
        if (item.id == appId) {
            outItem = item;
            return true;
        }
    }
    return false;
}

// ─────────────────────────────────────────────────────────────────────────────
// Pure Testable Helpers
// ─────────────────────────────────────────────────────────────────────────────

std::string AppUninstallerEngine::normalizeInstallDate(std::wstring_view raw) {
    std::wstring t = trimW(raw);
    if (t.empty()) return {};
    // YYYYMMDD
    if (t.size() == 8 && std::all_of(t.begin(), t.end(), [](wchar_t c) { return c >= L'0' && c <= L'9'; })) {
        int y = std::stoi(t.substr(0, 4));
        int m = std::stoi(t.substr(4, 2));
        int d = std::stoi(t.substr(6, 2));
        if (y >= 1995 && y <= 2100 && m >= 1 && m <= 12 && d >= 1 && d <= 31) {
            std::ostringstream oss;
            oss << std::setw(4) << std::setfill('0') << y << '-'
                << std::setw(2) << std::setfill('0') << m << '-'
                << std::setw(2) << std::setfill('0') << d;
            return oss.str();
        }
    }
    // YYYY-MM-DD or YYYY/MM/DD
    if (t.size() >= 10 && (t[4] == L'-' || t[4] == L'/') && (t[7] == L'-' || t[7] == L'/')) {
        std::wstring digits = t.substr(0, 4) + t.substr(5, 2) + t.substr(8, 2);
        return normalizeInstallDate(digits);
    }
    // MM/DD/YYYY or DD/MM/YYYY (e.g. Adobe writes "11/16/2026")
    if (t.size() >= 10 && (t[2] == L'/' || t[2] == L'-') && (t[5] == L'/' || t[5] == L'-')) {
        const std::wstring p1 = t.substr(0, 2);
        const std::wstring p2 = t.substr(3, 2);
        const std::wstring yr = t.substr(6, 4);
        auto allDigits = [](const std::wstring& w) {
            return std::all_of(w.begin(), w.end(), [](wchar_t c) { return c >= L'0' && c <= L'9'; });
        };
        if (allDigits(p1) && allDigits(p2) && allDigits(yr)) {
            const int a = std::stoi(p1);
            const int b = std::stoi(p2);
            int m = a;
            int d = b;
            if (a > 12 && b <= 12) {
                m = b;
                d = a;
            }
            if (m >= 1 && m <= 12 && d >= 1 && d <= 31) {
                std::wstring mm = (m < 10 ? L"0" : L"") + std::to_wstring(m);
                std::wstring dd = (d < 10 ? L"0" : L"") + std::to_wstring(d);
                return normalizeInstallDate(yr + mm + dd);
            }
        }
    }
    return {};
}

NormalizedCommand AppUninstallerEngine::normalizeUninstallCommand(std::wstring_view rawCmd) {
    NormalizedCommand out{};
    std::wstring cmd = expandEnvW(trimW(rawCmd));
    if (cmd.empty()) return out;

    if (cmd.front() == L'"') {
        const size_t closeQuote = cmd.find(L'"', 1);
        if (closeQuote == std::wstring::npos) return out;
        out.exePath = trimW(cmd.substr(1, closeQuote - 1));
        out.args = trimW(cmd.substr(closeQuote + 1));
    } else {
        // Match known executable boundary even when unquoted path contains spaces
        const std::wstring lower = toLowerW(cmd);
        size_t splitPos = std::wstring::npos;
        for (const wchar_t* ext : {L".exe", L".cmd", L".bat", L".msi"}) {
            const size_t extLen = wcslen(ext);
            size_t searchFrom = 0;
            while (true) {
                const size_t hit = lower.find(ext, searchFrom);
                if (hit == std::wstring::npos) break;
                const size_t end = hit + extLen;
                if (end == lower.size() || lower[end] == L' ' || lower[end] == L'\t') {
                    splitPos = end;
                    break;
                }
                searchFrom = end;
            }
            if (splitPos != std::wstring::npos) break;
        }
        if (splitPos != std::wstring::npos) {
            out.exePath = trimW(cmd.substr(0, splitPos));
            out.args = trimW(cmd.substr(splitPos));
        } else {
            const size_t ws = cmd.find_first_of(L" \t");
            if (ws == std::wstring::npos) {
                out.exePath = cmd;
            } else {
                out.exePath = trimW(cmd.substr(0, ws));
                out.args = trimW(cmd.substr(ws + 1));
            }
        }
    }

    if (out.exePath.empty()) return out;
    out.valid = true;

    const std::wstring exeLower = toLowerW(out.exePath);
    if (exeLower == L"msiexec" || exeLower == L"msiexec.exe" ||
        (exeLower.size() >= 12 && exeLower.compare(exeLower.size() - 12, 12, L"\\msiexec.exe") == 0)) {
        out.isMsiExec = true;
        // Rewrite /I{GUID} or -i{GUID} into /X{GUID} for uninstall
        for (size_t i = 0; i + 1 < out.args.size(); ++i) {
            if ((out.args[i] == L'/' || out.args[i] == L'-') &&
                (out.args[i + 1] == L'I' || out.args[i + 1] == L'i')) {
                const bool leftOk = (i == 0 || out.args[i - 1] == L' ' || out.args[i - 1] == L'\t');
                const bool rightOk = (i + 2 < out.args.size() &&
                                      (out.args[i + 2] == L' ' || out.args[i + 2] == L'\t' || out.args[i + 2] == L'{'));
                if (leftOk && rightOk) {
                    out.args[i] = L'/';
                    out.args[i + 1] = L'X';
                    break;
                }
            }
        }
    } else if (exeLower.size() >= 4 && exeLower.compare(exeLower.size() - 4, 4, L".msi") == 0) {
        out.isMsiExec = true;
        out.args = L"/X \"" + out.exePath + L"\"";
        out.exePath = L"msiexec.exe";
    }

    return out;
}

std::wstring AppUninstallerEngine::stripIconLocation(std::wstring_view raw) {
    std::wstring s = expandEnvW(trimW(raw));
    if (s.empty()) return {};
    if (s.front() == L'"') {
        const size_t close = s.find(L'"', 1);
        if (close != std::wstring::npos) {
            return trimW(s.substr(1, close - 1));
        }
    }
    const size_t comma = s.rfind(L',');
    if (comma != std::wstring::npos) {
        const std::wstring tail = trimW(s.substr(comma + 1));
        bool isIndex = !tail.empty();
        for (size_t i = 0; i < tail.size(); ++i) {
            const wchar_t c = tail[i];
            if (!(c >= L'0' && c <= L'9') && !(i == 0 && c == L'-')) {
                isIndex = false;
                break;
            }
        }
        if (isIndex) {
            s = trimW(s.substr(0, comma));
        }
    }
    return stripQuotesW(s);
}

bool AppUninstallerEngine::isProtectedPath(std::wstring_view absPath,
                                           const std::vector<std::wstring>& extraProtectedPaths) {
    const std::wstring norm = normalizePathForCompare(absPath);
    if (norm.empty()) return true;
    // Block drive roots like "c:", "c:\"
    if (norm.size() <= 3 && norm.size() >= 2 && std::iswalpha(norm[0]) && norm[1] == L':') {
        return true;
    }
    // Block UNC shares root
    if (norm.rfind(L"\\\\", 0) == 0 && std::count(norm.begin() + 2, norm.end(), L'\\') <= 1) {
        return true;
    }

    static const std::vector<std::wstring> kBaseProtected = collectProtectedRoots();
    auto checkProtected = [&norm](const std::wstring& root) {
        if (root.empty()) return false;
        if (norm == root) return true;
        // Never allow deleting a parent directory of FuyuKit or any protected root
        if (root.rfind(norm + L"\\", 0) == 0) return true;
        return false;
    };

    for (const auto& root : kBaseProtected) {
        if (checkProtected(root)) return true;
    }
    for (const auto& extra : extraProtectedPaths) {
        if (checkProtected(normalizePathForCompare(extra))) return true;
    }

    // Never allow touching direct contents of Windows or System32 or WinSxS
    const std::wstring winNorm = normalizePathForCompare(expandEnvW(L"%SystemRoot%"));
    if (!winNorm.empty() && norm.rfind(winNorm + L"\\", 0) == 0) {
        return true;
    }
    // Never allow deleting FuyuKit / Tools3000 own data folders
    if (norm.find(L"\\fuyukit") != std::wstring::npos || norm.find(L"\\tools3000") != std::wstring::npos) {
        const auto tailPos = norm.find_last_of(L'\\');
        const std::wstring leaf = (tailPos == std::wstring::npos) ? norm : norm.substr(tailPos + 1);
        if (leaf == L"fuyukit" || leaf == L"tools3000" ||
            norm.find(L"\\fuyukit\\") != std::wstring::npos ||
            norm.find(L"\\tools3000\\") != std::wstring::npos) {
            return true;
        }
    }
    // Protect Program Files\Common Files and WindowsApps subtree
    if (norm.find(L"\\program files\\windowsapps") != std::wstring::npos ||
        norm.find(L"\\program files\\common files\\microsoft shared") != std::wstring::npos) {
        return true;
    }
    return false;
}

bool AppUninstallerEngine::isReadableSizeDirectory(std::wstring_view absPath) {
    const std::wstring norm = normalizePathForCompare(absPath);
    if (norm.empty()) return false;
    if (norm.size() <= 3 && norm.size() >= 2 && std::iswalpha(norm[0]) && norm[1] == L':') {
        return false;
    }
    if (norm.rfind(L"\\\\", 0) == 0 && std::count(norm.begin() + 2, norm.end(), L'\\') <= 1) {
        return false;
    }
    // Allow read-only measurement inside WindowsApps\<package> (only block the root itself!)
    static const std::vector<std::wstring> kRoots = collectProtectedRoots();
    for (const auto& root : kRoots) {
        if (root.empty()) continue;
        if (norm == root) return false;
        if (root.rfind(norm + L"\\", 0) == 0) return false;
    }
    // Block arbitrary subtrees of %SystemRoot%
    const std::wstring winNorm = normalizePathForCompare(expandEnvW(L"%SystemRoot%"));
    if (!winNorm.empty() && norm.rfind(winNorm + L"\\", 0) == 0) {
        return false;
    }
    return true;
}

std::wstring AppUninstallerEngine::inferInstallDirectory(const InstalledAppItem& app) {
    if (!app.installLocation.empty()) {
        const std::wstring explicitW = stripQuotesW(WinUtils::utf8ToWstring(app.installLocation));
        if (!explicitW.empty()) {
            if (app.source == "msix") {
                if (isReadableSizeDirectory(explicitW)) return explicitW;
            } else if (!isProtectedPath(explicitW)) {
                return explicitW;
            }
        }
    }
    if (app.source == "msix") return {};

    auto isGenericContainerLeaf = [](const std::wstring& leafLow) {
        static const std::unordered_set<std::wstring> kContainers = {
            L"bin", L"lib", L"unins", L"uninstall", L"uninstaller", L"uninstallers",
            L"temp", L"tmp", L"download", L"downloads", L"desktop", L"documents",
            L"app", L"apps", L"game", L"games", L"media", L"tool", L"tools",
            L"software", L"systemtool", L"systemtools", L"install", L"setup",
            L"cache", L"program", L"programs", L"public", L"common", L"common files",
            L"system32", L"syswow64", L"windows", L"resources",
        };
        return kContainers.count(leafLow) > 0;
    };

    auto tryCandidateExe = [&](const std::wstring& exePath, bool allowStepUpFromBin) -> std::wstring {
        if (exePath.empty() || exePath.find(L'\\') == std::wstring::npos) return {};
        const std::wstring exeLow = toLowerW(exePath);
        for (const wchar_t* bad : {L"msiexec", L"rundll32", L"cmd.exe", L"powershell",
                                   L"wscript", L"cscript", L"explorer.exe", L"conhost"}) {
            if (exeLow.find(bad) != std::wstring::npos) return {};
        }
        fs::path parent = fs::path(exePath).parent_path();
        if (parent.empty()) return {};

        std::wstring parentW = parent.wstring();
        const std::wstring leafLow = toLowerW(parent.filename().wstring());
        if (allowStepUpFromBin && (leafLow == L"bin" || leafLow == L"unins" || leafLow == L"uninstall")) {
            fs::path grand = parent.parent_path();
            if (!grand.empty()) {
                const std::wstring grandW = grand.wstring();
                const std::wstring grandLeafLow = toLowerW(grand.filename().wstring());
                if (std::count(grandW.begin(), grandW.end(), L'\\') >= 2 &&
                    !isProtectedPath(grandW) &&
                    !isGenericContainerLeaf(grandLeafLow)) {
                    return grandW;
                }
            }
        }
        if (std::count(parentW.begin(), parentW.end(), L'\\') < 2) return {};
        if (isProtectedPath(parentW)) return {};
        if (isGenericContainerLeaf(leafLow)) return {};
        return parentW;
    };

    // Priority 1: UninstallString executable directory (more reliable than DisplayIcon, e.g. Sysdiag\uninst.exe vs Sysdiag\bin\app.exe)
    if (!app.uninstallString.empty()) {
        const auto cmd = normalizeUninstallCommand(WinUtils::utf8ToWstring(app.uninstallString));
        if (cmd.valid && !cmd.isMsiExec) {
            std::wstring inferred = tryCandidateExe(cmd.exePath, true);
            if (!inferred.empty()) return inferred;
        }
    }
    // Priority 2: DisplayIcon executable directory
    if (!app.displayIcon.empty()) {
        const std::wstring iconExe = stripIconLocation(WinUtils::utf8ToWstring(app.displayIcon));
        std::wstring inferred = tryCandidateExe(iconExe, true);
        if (!inferred.empty()) return inferred;
    }
    return {};
}

bool AppUninstallerEngine::isProtectedRegistryKey(std::wstring_view fullKeyPath) {
    std::wstring norm = trimW(fullKeyPath);
    std::replace(norm.begin(), norm.end(), L'/', L'\\');
    while (!norm.empty() && norm.back() == L'\\') norm.pop_back();
    const std::wstring lower = toLowerW(norm);
    if (lower.empty()) return true;

    // Must contain at least 3 segments: HIVE\Sub1\Sub2
    const size_t slashes = static_cast<size_t>(std::count(lower.begin(), lower.end(), L'\\'));
    if (slashes < 2) return true;

    // Protect FuyuKit / Tools3000 keys unconditionally
    if (lower.find(L"\\fuyukit") != std::wstring::npos || lower.find(L"\\tools3000") != std::wstring::npos) {
        return true;
    }

    static constexpr const wchar_t* kExactBlocked[] = {
        L"hklm\\software",
        L"hkcu\\software",
        L"hklm\\software\\wow6432node",
        L"hklm\\software\\classes",
        L"hkcu\\software\\classes",
        L"hklm\\software\\microsoft",
        L"hkcu\\software\\microsoft",
        L"hklm\\software\\policies",
        L"hkcu\\software\\policies",
        L"hklm\\software\\microsoft\\windows",
        L"hkcu\\software\\microsoft\\windows",
        L"hklm\\software\\microsoft\\windows\\currentversion",
        L"hkcu\\software\\microsoft\\windows\\currentversion",
        L"hklm\\software\\microsoft\\windows\\currentversion\\uninstall",
        L"hkcu\\software\\microsoft\\windows\\currentversion\\uninstall",
        L"hklm\\software\\wow6432node\\microsoft\\windows\\currentversion\\uninstall",
        L"hklm\\software\\microsoft\\windows\\currentversion\\run",
        L"hkcu\\software\\microsoft\\windows\\currentversion\\run",
        L"hklm\\system\\currentcontrolset\\services",
    };
    for (const wchar_t* blocked : kExactBlocked) {
        if (lower == blocked) return true;
    }
    // Block deleting top-level Software\<GenericVendor> directly
    if (slashes == 2) {
        const size_t lastSlash = lower.rfind(L'\\');
        const std::wstring leaf = lower.substr(lastSlash + 1);
        if (isGenericVendorToken(leaf)) return true;
    }
    // Never delete arbitrary keys inside Software\Microsoft\Windows except specific Uninstall\<subkey>
    const bool isUninstallLeaf =
        (lower.rfind(L"hklm\\software\\microsoft\\windows\\currentversion\\uninstall\\", 0) == 0 && slashes >= 6) ||
        (lower.rfind(L"hkcu\\software\\microsoft\\windows\\currentversion\\uninstall\\", 0) == 0 && slashes >= 6) ||
        (lower.rfind(L"hklm\\software\\wow6432node\\microsoft\\windows\\currentversion\\uninstall\\", 0) == 0 && slashes >= 7);
    if (!isUninstallLeaf &&
        (lower.rfind(L"hklm\\software\\microsoft\\", 0) == 0 ||
         lower.rfind(L"hkcu\\software\\microsoft\\", 0) == 0)) {
        return true;
    }
    return false;
}

bool AppUninstallerEngine::isGenericVendorToken(std::wstring_view token) {
    const std::wstring low = toLowerW(trimW(token));
    if (low.size() < 2) return true;
    static const std::unordered_set<std::wstring> kGeneric = {
        L"microsoft", L"windows", L"google", L"adobe", L"intel", L"nvidia", L"amd",
        L"realtek", L"apple", L"oracle", L"mozilla", L"valve", L"steam", L"common",
        L"files", L"common files", L"software", L"corp", L"corporation", L"inc",
        L"llc", L"ltd", L"gmbh", L"co", L"technologies", L"technology", L"systems",
        L"studio", L"studios", L"labs", L"app", L"apps", L"client", L"desktop",
        L"update", L"updater", L"setup", L"installer", L"uninstall", L"uninstaller",
        L"runtime", L"redist", L"redistributable", L"x64", L"x86", L"arm64",
        L"bin", L"lib", L"data", L"temp", L"cache", L"config", L"program", L"programs",
        L"packages", L"plugins", L"extensions", L"shared", L"tools", L"utils",
        L"default", L"public", L"user", L"users", L"system", L"unknown",
    };
    return kGeneric.count(low) > 0;
}

std::string AppUninstallerEngine::classifyLeftoverConfidence(const InstalledAppItem& app,
                                                             std::wstring_view candidateName,
                                                             bool isExactInstallLocation,
                                                             bool isExactPathRef,
                                                             bool isVendorAndProductPair) {
    if (isExactInstallLocation || isExactPathRef) return "high";

    const std::wstring cand = toLowerW(trimW(candidateName));
    if (cand.size() < 3 || isGenericVendorToken(cand)) return "reject";

    const std::wstring appName = toLowerW(trimW(WinUtils::utf8ToWstring(app.name)));
    if (appName.empty()) return "reject";

    if (isVendorAndProductPair && cand == appName) return "high";
    if (cand == appName) return "high";

    // Strip version suffixes from appName (e.g. "7-Zip 24.09 (x64)" -> "7-Zip")
    std::wstring baseName = appName;
    const size_t paren = baseName.find(L'(');
    if (paren != std::wstring::npos && paren >= 3) baseName = trimW(baseName.substr(0, paren));
    while (!baseName.empty() && (std::iswdigit(baseName.back()) || baseName.back() == L'.' || baseName.back() == L' ' || baseName.back() == L'-')) {
        baseName.pop_back();
    }
    if (baseName.size() >= 3 && !isGenericVendorToken(baseName)) {
        if (cand == baseName) return isVendorAndProductPair ? "high" : "medium";
        if (cand.size() >= 4 && containsTokenBoundary(cand, baseName)) return "medium";
    }
    if (cand.size() >= 4 && containsTokenBoundary(appName, cand) && !isGenericVendorToken(cand)) {
        return "low";
    }
    return "reject";
}

bool AppUninstallerEngine::detectOrphanedUninstallEntry(const InstalledAppItem& app) {
    if (app.source == "msix") return false;
    if (app.uninstallString.empty()) return true;
    const auto cmd = normalizeUninstallCommand(WinUtils::utf8ToWstring(app.uninstallString));
    if (!cmd.valid) return true;
    if (cmd.isMsiExec) return false;
    const std::wstring exeLow = toLowerW(cmd.exePath);
    if (exeLow.find(L"rundll32") != std::wstring::npos || exeLow.find(L"cmd.exe") != std::wstring::npos) {
        return false;
    }
    if (cmd.exePath.find(L'\\') != std::wstring::npos || cmd.exePath.find(L':') != std::wstring::npos) {
        std::error_code ec;
        return !fs::exists(cmd.exePath, ec);
    }
    return false;
}

bool AppUninstallerEngine::matchesAppSearch(const InstalledAppItem& app, std::string_view queryLower) {
    if (queryLower.empty()) return true;
    const std::string q = toLowerAscii(queryLower);
    const std::string nameLow = toLowerAscii(app.name);
    if (nameLow.find(q) != std::string::npos) return true;
    if (toLowerAscii(app.publisher).find(q) != std::string::npos) return true;
    if (toLowerAscii(app.version).find(q) != std::string::npos) return true;
    if (toLowerAscii(app.installLocation).find(q) != std::string::npos) return true;
    if (q.size() >= 2) {
        const std::string acronym = buildAcronymAscii(app.name);
        if (!acronym.empty() && acronym.find(q) == 0) return true;
    }
    return false;
}

std::string AppUninstallerEngine::escapeCsvCell(std::string_view cell) {
    std::string safe(cell);
    // Neutralize CSV formula injection (Excel/Calc)
    if (!safe.empty() && (safe[0] == '=' || safe[0] == '+' || safe[0] == '-' || safe[0] == '@')) {
        safe.insert(safe.begin(), '\'');
    }
    bool needsQuote = false;
    std::string out;
    out.reserve(safe.size() + 4);
    for (char c : safe) {
        if (c == '"' || c == ',' || c == '\n' || c == '\r') needsQuote = true;
        if (c == '"') out.push_back('"');
        out.push_back(c);
    }
    if (needsQuote) {
        return "\"" + out + "\"";
    }
    return out;
}

std::string AppUninstallerEngine::formatAppsAsCsv(const std::vector<InstalledAppItem>& apps) {
    std::ostringstream oss;
    // UTF-8 BOM so Excel opens Chinese names cleanly
    oss << "\xEF\xBB\xBF";
    oss << "Name,Publisher,Version,InstallDate,SizeBytes,Source,Architecture,InstallLocation,RegistryKey\r\n";
    for (const auto& a : apps) {
        oss << escapeCsvCell(a.name) << ','
            << escapeCsvCell(a.publisher) << ','
            << escapeCsvCell(a.version) << ','
            << escapeCsvCell(a.installDate) << ','
            << a.estimatedSizeBytes << ','
            << escapeCsvCell(a.source) << ','
            << escapeCsvCell(a.arch) << ','
            << escapeCsvCell(a.installLocation) << ','
            << escapeCsvCell(a.registryHive.empty() ? a.packageFullName : (a.registryHive + "\\" + a.registryKeyPath))
            << "\r\n";
    }
    return oss.str();
}

std::string AppUninstallerEngine::escapeHtml(std::string_view text) {
    std::string out;
    out.reserve(text.size());
    for (char c : text) {
        switch (c) {
            case '&': out += "&amp;"; break;
            case '<': out += "&lt;"; break;
            case '>': out += "&gt;"; break;
            case '"': out += "&quot;"; break;
            case '\'': out += "&#39;"; break;
            default: out.push_back(c); break;
        }
    }
    return out;
}

std::string AppUninstallerEngine::formatAppsAsHtml(const std::vector<InstalledAppItem>& apps) {
    std::ostringstream oss;
    oss << "<!DOCTYPE html><html lang=\"en\"><head><meta charset=\"utf-8\">"
        << "<title>FuyuKit Installed Software Report</title>"
        << "<style>body{font-family:system-ui,-apple-system,sans-serif;margin:24px;color:#0f172a;background:#f8fafc}"
        << "h1{font-size:20px;margin:0 0 12px}table{width:100%;border-collapse:collapse;background:#fff;border-radius:8px;overflow:hidden}"
        << "th,td{padding:8px 12px;border-bottom:1px solid #e2e8f0;text-align:left;font-size:13px}"
        << "th{background:#f1f5f9;font-weight:600}tr:hover td{background:#f8fafc}</style></head><body>"
        << "<h1>Installed Software (" << apps.size() << ")</h1>"
        << "<table><thead><tr><th>Name</th><th>Publisher</th><th>Version</th><th>Install Date</th>"
        << "<th>Size (MB)</th><th>Source</th><th>Location</th></tr></thead><tbody>";
    for (const auto& a : apps) {
        const double mb = static_cast<double>(a.estimatedSizeBytes) / (1024.0 * 1024.0);
        oss << "<tr><td>" << escapeHtml(a.name) << "</td>"
            << "<td>" << escapeHtml(a.publisher) << "</td>"
            << "<td>" << escapeHtml(a.version) << "</td>"
            << "<td>" << escapeHtml(a.installDate) << "</td>"
            << "<td>" << std::fixed << std::setprecision(1) << mb << "</td>"
            << "<td>" << escapeHtml(a.source) << "</td>"
            << "<td>" << escapeHtml(a.installLocation) << "</td></tr>";
    }
    oss << "</tbody></table></body></html>";
    return oss.str();
}

std::string AppUninstallerEngine::escapeRegString(std::wstring_view value) {
    std::string utf8 = WinUtils::wstringToUtf8(std::wstring(value));
    std::string out;
    out.reserve(utf8.size() + 8);
    for (char c : utf8) {
        if (c == '\\') out += "\\\\";
        else if (c == '"') out += "\\\"";
        else out.push_back(c);
    }
    return out;
}

std::string AppUninstallerEngine::formatRegDword(uint32_t value) {
    std::ostringstream oss;
    oss << "dword:" << std::hex << std::nouppercase << std::setw(8) << std::setfill('0') << value;
    return oss.str();
}

std::string AppUninstallerEngine::formatRegBinary(const std::string& typePrefix,
                                                  const uint8_t* data,
                                                  size_t len) {
    static constexpr char kHex[] = "0123456789abcdef";
    std::string out = typePrefix + ":";
    for (size_t i = 0; i < len; ++i) {
        if (i > 0) out.push_back(',');
        out.push_back(kHex[(data[i] >> 4) & 0x0F]);
        out.push_back(kHex[data[i] & 0x0F]);
    }
    return out;
}

std::string AppUninstallerEngine::sanitizeFilenameComponent(std::string_view raw) {
    std::string out;
    out.reserve(std::min<size_t>(raw.size(), 64));
    for (unsigned char c : raw) {
        if (out.size() >= 64) break;
        if (c < 0x20 || c == '<' || c == '>' || c == ':' || c == '"' ||
            c == '/' || c == '\\' || c == '|' || c == '?' || c == '*') {
            out.push_back('_');
        } else {
            out.push_back(static_cast<char>(c));
        }
    }
    while (!out.empty() && (out.back() == ' ' || out.back() == '.')) out.pop_back();
    return out.empty() ? "app" : out;
}

std::wstring AppUninstallerEngine::buildOnlineSearchUrl(std::string_view name, std::string_view publisher) {
    std::string q(name);
    if (!publisher.empty() && toLowerAscii(name).find(toLowerAscii(publisher)) == std::string::npos) {
        q += " ";
        q += publisher;
    }
    return WinUtils::utf8ToWstring("https://www.google.com/search?q=" + urlEncodeUtf8(q));
}

// ─────────────────────────────────────────────────────────────────────────────
// App Enumeration (Win32 Registry + WinRT MSIX/UWP)
// ─────────────────────────────────────────────────────────────────────────────

std::vector<InstalledAppItem> AppUninstallerEngine::enumerateWin32Apps(bool includeSystemComponents,
                                                                       bool includeUpdates) {
    struct ScanRoot {
        HKEY root;
        const char* hiveName;
        REGSAM viewFlag;
        const char* viewName;
        const char* archHint;
        bool requiresAdmin;
    };

    const ScanRoot roots[] = {
        {HKEY_LOCAL_MACHINE, "HKLM", KEY_WOW64_64KEY, "64", "x64", true},
        {HKEY_LOCAL_MACHINE, "HKLM", KEY_WOW64_32KEY, "32", "x86", true},
        {HKEY_CURRENT_USER,  "HKCU", KEY_WOW64_64KEY, "64", "",    false},
    };

    std::vector<InstalledAppItem> apps;
    std::unordered_set<std::string> seenIds;

    for (const auto& sr : roots) {
        HKEY hUninstall = nullptr;
        if (RegOpenKeyExW(sr.root, kUninstallKeyPath, 0, KEY_READ | sr.viewFlag, &hUninstall) != ERROR_SUCCESS) {
            continue;
        }

        DWORD index = 0;
        std::wstring subkeyBuf(512, L'\0');
        while (true) {
            DWORD nameLen = static_cast<DWORD>(subkeyBuf.size());
            const LONG rc = RegEnumKeyExW(hUninstall, index++, subkeyBuf.data(), &nameLen,
                                          nullptr, nullptr, nullptr, nullptr);
            if (rc == ERROR_NO_MORE_ITEMS) break;
            if (rc != ERROR_SUCCESS) continue;

            const std::wstring subkey(subkeyBuf.data(), nameLen);
            HKEY hApp = nullptr;
            if (RegOpenKeyExW(hUninstall, subkey.c_str(), 0, KEY_READ | sr.viewFlag, &hApp) != ERROR_SUCCESS) {
                continue;
            }

            std::wstring displayName;
            if (!readRegString(hApp, L"DisplayName", displayName)) {
                RegCloseKey(hApp);
                continue;
            }

            DWORD sysComp = 0;
            const bool isSys = readRegDword(hApp, L"SystemComponent", sysComp) && sysComp == 1;
            std::wstring releaseType;
            readRegString(hApp, L"ReleaseType", releaseType);
            std::wstring parentKey;
            readRegString(hApp, L"ParentKeyName", parentKey);
            const std::wstring rtLow = toLowerW(releaseType);
            const bool isUpd = !parentKey.empty() ||
                               rtLow.find(L"update") != std::wstring::npos ||
                               rtLow.find(L"hotfix") != std::wstring::npos ||
                               subkey.rfind(L"KB", 0) == 0;

            if ((isSys && !includeSystemComponents) || (isUpd && !includeUpdates)) {
                RegCloseKey(hApp);
                continue;
            }

            InstalledAppItem item;
            item.source = "win32";
            item.registryHive = sr.hiveName;
            item.registryView = sr.viewName;
            item.registrySubkey = sanitizeForJsonUtf8(subkey);
            item.registryKeyPath = sanitizeForJsonUtf8(std::wstring(kUninstallKeyPath) + L"\\" + subkey);
            item.id = "win32:" + item.registryHive + ":" + item.registryView + ":" + item.registrySubkey;
            if (!seenIds.insert(item.id).second) {
                RegCloseKey(hApp);
                continue;
            }

            std::wstring publisher, version, installDate, installLoc, icon, uninst, quietUninst, url, help;
            readRegString(hApp, L"Publisher", publisher);
            readRegString(hApp, L"DisplayVersion", version);
            readRegString(hApp, L"InstallDate", installDate);
            readRegString(hApp, L"InstallLocation", installLoc);
            readRegString(hApp, L"DisplayIcon", icon);
            readRegString(hApp, L"UninstallString", uninst);
            readRegString(hApp, L"QuietUninstallString", quietUninst);
            readRegString(hApp, L"URLInfoAbout", url);
            readRegString(hApp, L"HelpLink", help);

            DWORD estimatedKb = 0;
            if (readRegDword(hApp, L"EstimatedSize", estimatedKb) && estimatedKb > 0) {
                item.estimatedSizeBytes = static_cast<uint64_t>(estimatedKb) * 1024ULL;
                item.sizeComputed = false;
            }

            item.name = sanitizeForJsonUtf8(displayName);
            item.publisher = sanitizeForJsonUtf8(publisher);
            item.version = sanitizeForJsonUtf8(version);
            item.installDateRaw = sanitizeForJsonUtf8(installDate);
            item.installDate = normalizeInstallDate(installDate);
            int64_t keyWriteMs = 0;
            const std::string keyWriteDate = queryKeyLastWriteDate(hApp, keyWriteMs);
            if (item.installDate.empty()) {
                item.installDate = keyWriteDate;
                item.installTimestamp = keyWriteMs;
            } else if (keyWriteDate == item.installDate) {
                item.installTimestamp = keyWriteMs;
            }
            item.installLocation = sanitizeForJsonUtf8(stripQuotesW(installLoc));
            item.displayIcon = sanitizeForJsonUtf8(icon);
            item.uninstallString = sanitizeForJsonUtf8(uninst);
            item.quietUninstallString = sanitizeForJsonUtf8(quietUninst);
            item.urlInfoAbout = sanitizeForJsonUtf8(url);
            item.helpLink = sanitizeForJsonUtf8(help);
            item.arch = sr.archHint;
            item.isSystemComponent = isSys;
            item.isUpdate = isUpd;
            item.canQuietUninstall = !item.quietUninstallString.empty();
            item.requiresAdmin = sr.requiresAdmin;
            if (item.installLocation.empty()) {
                const std::wstring inferred = inferInstallDirectory(item);
                if (!inferred.empty()) {
                    item.installLocation = sanitizeForJsonUtf8(inferred);
                }
            }
            if ((item.installDate.empty() || item.installTimestamp == 0) && !item.installLocation.empty()) {
                int64_t dirMs = 0;
                const std::string dirDate = queryPathCreationDate(WinUtils::utf8ToWstring(item.installLocation), dirMs);
                if (item.installDate.empty()) {
                    item.installDate = dirDate;
                    item.installTimestamp = dirMs;
                } else if (dirDate == item.installDate) {
                    item.installTimestamp = dirMs;
                }
            }
            item.isOrphaned = detectOrphanedUninstallEntry(item);

            RegCloseKey(hApp);
            apps.push_back(std::move(item));
        }
        RegCloseKey(hUninstall);
    }
    return apps;
}

std::vector<InstalledAppItem> AppUninstallerEngine::enumerateMsixApps(bool includeSystemComponents) {
    std::vector<InstalledAppItem> apps;
    try {
        // Guard apartment init on worker thread; S_FALSE/RPC_E_CHANGED_MODE are benign
        winrt::init_apartment(winrt::apartment_type::multi_threaded);
    } catch (...) {
        // Already initialized in STA/MTA — safe to continue
    }

    try {
        using winrt::Windows::Management::Deployment::PackageManager;
        using winrt::Windows::ApplicationModel::PackageSignatureKind;

        PackageManager pm;
        auto packages = pm.FindPackagesForUser(L"");
        for (const auto& pkg : packages) {
            try {
                if (pkg.IsFramework() || pkg.IsResourcePackage() || pkg.IsBundle()) continue;
                const bool isSystem = (pkg.SignatureKind() == PackageSignatureKind::System);
                if (isSystem && !includeSystemComponents) continue;

                const auto idObj = pkg.Id();
                const std::wstring fullName(idObj.FullName().c_str());
                const std::wstring familyName(idObj.FamilyName().c_str());
                const std::wstring pkgName(idObj.Name().c_str());

                std::wstring dispName;
                std::wstring pubDisp;
                try {
                    dispName = pkg.DisplayName().c_str();
                } catch (...) {}
                try {
                    pubDisp = pkg.PublisherDisplayName().c_str();
                } catch (...) {}
                if (dispName.empty()) dispName = pkgName;
                if (dispName.empty()) continue;

                // Skip raw ms-resource:// placeholder strings when not resolved
                if (dispName.rfind(L"ms-resource:", 0) == 0 && !includeSystemComponents) {
                    continue;
                }

                InstalledAppItem item;
                item.source = "msix";
                item.packageFullName = sanitizeForJsonUtf8(fullName);
                item.packageFamilyName = sanitizeForJsonUtf8(familyName);
                item.id = "msix:" + item.packageFullName;
                item.name = sanitizeForJsonUtf8(dispName);
                item.publisher = sanitizeForJsonUtf8(pubDisp);

                const auto ver = idObj.Version();
                std::ostringstream verOss;
                verOss << ver.Major << '.' << ver.Minor << '.' << ver.Build << '.' << ver.Revision;
                item.version = verOss.str();
                item.arch = normalizeArchFromMachine(static_cast<uint16_t>(idObj.Architecture()));

                try {
                    const auto installFolder = pkg.InstalledLocation();
                    if (installFolder) {
                        item.installLocation = sanitizeForJsonUtf8(std::wstring(installFolder.Path().c_str()));
                    }
                } catch (...) {}

                try {
                    const auto dt = pkg.InstalledDate();
                    const auto sysTime = winrt::clock::to_sys(dt);
                    const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(sysTime.time_since_epoch()).count();
                    if (ms > 0) item.installTimestamp = static_cast<int64_t>(ms);
                    const std::time_t tt = std::chrono::system_clock::to_time_t(sysTime);
                    std::tm tmBuf{};
                    if (localtime_s(&tmBuf, &tt) == 0) {
                        std::ostringstream dOss;
                        dOss << std::setw(4) << std::setfill('0') << (tmBuf.tm_year + 1900) << '-'
                             << std::setw(2) << std::setfill('0') << (tmBuf.tm_mon + 1) << '-'
                             << std::setw(2) << std::setfill('0') << tmBuf.tm_mday;
                        item.installDate = dOss.str();
                    }
                } catch (...) {}

                item.isSystemComponent = isSystem;
                item.isNonRemovable = isSystem;
                item.requiresAdmin = false;
                apps.push_back(std::move(item));
            } catch (...) {
                continue;
            }
        }
    } catch (const winrt::hresult_error& e) {
        LOG_WARN("AppUninstallerEngine: MSIX enumeration failed, hr=0x{:08X}",
                 static_cast<unsigned>(e.code()));
    } catch (...) {
        LOG_WARN("AppUninstallerEngine: MSIX enumeration threw unknown error");
    }
    return apps;
}

std::vector<InstalledAppItem> AppUninstallerEngine::enumerateApps(bool includeSystemComponents,
                                                                  bool includeUpdates) {
    auto win32 = enumerateWin32Apps(includeSystemComponents, includeUpdates);
    auto msix = enumerateMsixApps(includeSystemComponents);

    std::vector<InstalledAppItem> combined;
    combined.reserve(win32.size() + msix.size());
    for (auto& a : win32) combined.push_back(std::move(a));
    for (auto& a : msix) combined.push_back(std::move(a));

    // Tag apps that have saved Install Monitor traces (single fast directory read)
    const auto traces = AppUninstallerMonitor::listTraces();
    if (!traces.empty()) {
        std::unordered_map<std::string, std::string> byAppId;
        std::unordered_map<std::string, std::string> byLocNorm;
        for (const auto& tr : traces) {
            if (!tr.appId.empty()) byAppId[tr.appId] = tr.traceId;
            if (!tr.installLocation.empty()) {
                byLocNorm[toLowerAscii(WinUtils::wstringToUtf8(normalizePathForCompare(WinUtils::utf8ToWstring(tr.installLocation))))] = tr.traceId;
            }
        }
        for (auto& a : combined) {
            auto it = byAppId.find(a.id);
            if (it != byAppId.end()) {
                a.hasTrace = true;
                a.traceId = it->second;
            } else if (!a.installLocation.empty()) {
                const std::string locKey = toLowerAscii(WinUtils::wstringToUtf8(normalizePathForCompare(WinUtils::utf8ToWstring(a.installLocation))));
                auto it2 = byLocNorm.find(locKey);
                if (it2 != byLocNorm.end()) {
                    a.hasTrace = true;
                    a.traceId = it2->second;
                }
            }
        }
    }

    std::sort(combined.begin(), combined.end(), [](const InstalledAppItem& a, const InstalledAppItem& b) {
        const std::string la = toLowerAscii(a.name);
        const std::string lb = toLowerAscii(b.name);
        if (la != lb) return la < lb;
        return a.id < b.id;
    });

    {
        std::lock_guard<std::mutex> lock(m_cacheMutex);
        if (includeSystemComponents && includeUpdates) {
            m_cachedApps = combined;
        } else {
            // Merge into cache so findAppById works across filter states
            std::unordered_map<std::string, InstalledAppItem> byId;
            for (auto& existing : m_cachedApps) byId[existing.id] = std::move(existing);
            for (const auto& fresh : combined) byId[fresh.id] = fresh;
            m_cachedApps.clear();
            m_cachedApps.reserve(byId.size());
            for (auto& kv : byId) m_cachedApps.push_back(std::move(kv.second));
        }
    }
    return combined;
}

std::vector<std::pair<std::string, uint64_t>> AppUninstallerEngine::computeAppSizes(
    const std::vector<std::string>& appIds) {
    std::vector<std::pair<std::string, uint64_t>> results;
    if (appIds.empty()) return results;

    std::vector<InstalledAppItem> targets;
    {
        std::lock_guard<std::mutex> lock(m_cacheMutex);
        std::unordered_set<std::string> wanted(appIds.begin(), appIds.end());
        for (const auto& item : m_cachedApps) {
            if (wanted.count(item.id) &&
                (!item.installLocation.empty() || !item.packageFamilyName.empty() ||
                 !item.uninstallString.empty() || !item.displayIcon.empty())) {
                targets.push_back(item);
            }
        }
    }

    const std::wstring localAppData = getKnownFolderW(FOLDERID_LocalAppData);
    for (const auto& t : targets) {
        uint64_t bytes = 0;
        const std::wstring dirW = inferInstallDirectory(t);
        if (!dirW.empty() && isReadableSizeDirectory(dirW)) {
            bytes += computeDirectorySizeBounded(fs::path(dirW));
        }
        if (t.source == "msix" && !t.packageFamilyName.empty() && !localAppData.empty()) {
            const fs::path pkgDataDir = fs::path(localAppData) / L"Packages" / WinUtils::utf8ToWstring(t.packageFamilyName);
            if (isReadableSizeDirectory(pkgDataDir.wstring())) {
                bytes += computeDirectorySizeBounded(pkgDataDir, 60000);
            }
        }
        if (bytes > 0) {
            results.emplace_back(t.id, bytes);
        }
    }

    if (!results.empty()) {
        std::lock_guard<std::mutex> lock(m_cacheMutex);
        std::unordered_map<std::string, uint64_t> computed(results.begin(), results.end());
        for (auto& item : m_cachedApps) {
            auto it = computed.find(item.id);
            if (it != computed.end()) {
                item.estimatedSizeBytes = it->second;
                item.sizeComputed = true;
            }
        }
    }
    return results;
}

bool AppUninstallerEngine::isAppStillPresent(const InstalledAppItem& app) const {
    if (app.source == "msix") {
        try {
            winrt::Windows::Management::Deployment::PackageManager pm;
            auto pkgs = pm.FindPackagesForUser(L"");
            const std::wstring target = WinUtils::utf8ToWstring(app.packageFullName);
            for (const auto& pkg : pkgs) {
                if (pkg.Id().FullName() == target) return true;
            }
            return false;
        } catch (...) {
            return false;
        }
    }
    HKEY root = (app.registryHive == "HKCU") ? HKEY_CURRENT_USER : HKEY_LOCAL_MACHINE;
    REGSAM view = (app.registryView == "32") ? KEY_WOW64_32KEY : KEY_WOW64_64KEY;
    HKEY hKey = nullptr;
    if (RegOpenKeyExW(root, WinUtils::utf8ToWstring(app.registryKeyPath).c_str(), 0, KEY_READ | view, &hKey) == ERROR_SUCCESS) {
        RegCloseKey(hKey);
        return true;
    }
    return false;
}

// ─────────────────────────────────────────────────────────────────────────────
// Uninstall Execution
// ─────────────────────────────────────────────────────────────────────────────

UninstallRunResult AppUninstallerEngine::runUninstall(const std::string& appId,
                                                      bool quiet,
                                                      uint32_t waitTimeoutMs) {
    UninstallRunResult res;
    InstalledAppItem app;
    if (!findAppById(appId, app)) {
        res.error = "App entry not found";
        return res;
    }

    if (app.source == "msix") {
        res.isMsix = true;
        if (app.isNonRemovable) {
            res.error = "System package cannot be removed";
            return res;
        }
        try {
            winrt::init_apartment(winrt::apartment_type::multi_threaded);
        } catch (...) {}
        try {
            winrt::Windows::Management::Deployment::PackageManager pm;
            auto op = pm.RemovePackageAsync(WinUtils::utf8ToWstring(app.packageFullName));
            const auto status = op.get();
            if (!status.ErrorText().empty()) {
                res.error = sanitizeForJsonUtf8(std::wstring(status.ErrorText().c_str()));
                res.success = false;
            } else {
                res.success = true;
            }
            res.stillInstalled = isAppStillPresent(app);
            if (!res.stillInstalled) {
                res.success = true;
            } else if (res.success && res.error.empty()) {
                res.success = false;
                res.error = "Package is still registered after removal request";
            }
        } catch (const winrt::hresult_error& e) {
            res.success = false;
            res.error = sanitizeForJsonUtf8(std::wstring(e.message().c_str()));
        }
        return res;
    }

    const bool useQuiet = quiet && !app.quietUninstallString.empty();
    res.usedQuiet = useQuiet;
    const std::string& rawCmd = useQuiet ? app.quietUninstallString : app.uninstallString;
    if (rawCmd.empty()) {
        res.error = "No uninstall command registered for this app";
        return res;
    }

    const auto cmd = normalizeUninstallCommand(WinUtils::utf8ToWstring(rawCmd));
    if (!cmd.valid) {
        res.error = "Failed to parse uninstall command";
        return res;
    }

    SHELLEXECUTEINFOW sei{};
    sei.cbSize = sizeof(sei);
    sei.fMask = SEE_MASK_NOCLOSEPROCESS | SEE_MASK_NOASYNC;
    sei.lpVerb = app.requiresAdmin ? L"runas" : L"open";
    sei.lpFile = cmd.exePath.c_str();
    sei.lpParameters = cmd.args.empty() ? nullptr : cmd.args.c_str();
    sei.nShow = useQuiet ? SW_HIDE : SW_SHOWNORMAL;

    if (!ShellExecuteExW(&sei)) {
        const DWORD err = GetLastError();
        if (err == ERROR_CANCELLED) {
            res.cancelled = true;
            res.error = "Elevation cancelled by user";
            return res;
        }
        if (err == ERROR_ELEVATION_REQUIRED && !app.requiresAdmin) {
            sei.lpVerb = L"runas";
            if (!ShellExecuteExW(&sei)) {
                const DWORD err2 = GetLastError();
                res.cancelled = (err2 == ERROR_CANCELLED);
                res.error = res.cancelled ? "Elevation cancelled by user" : ("Failed to launch uninstaller (error " + std::to_string(err2) + ")");
                return res;
            }
        } else {
            res.error = "Failed to launch uninstaller (error " + std::to_string(err) + ")";
            return res;
        }
    }

    const auto startTick = GetTickCount64();
    const uint64_t deadline = startTick + static_cast<uint64_t>(waitTimeoutMs);

    if (sei.hProcess) {
        const DWORD rootPid = GetProcessId(sei.hProcess);
        std::unordered_set<DWORD> trackedPids;
        if (rootPid != 0) trackedPids.insert(rootPid);

        while (GetTickCount64() < deadline) {
            const DWORD waitRes = WaitForSingleObject(sei.hProcess, 400);
            const auto children = findChildPids(trackedPids);
            for (DWORD cpid : children) trackedPids.insert(cpid);

            if (waitRes == WAIT_OBJECT_0) {
                DWORD exitCode = 0;
                GetExitCodeProcess(sei.hProcess, &exitCode);
                res.exitCode = exitCode;
                // Wait briefly for detached helper uninstallers (NSIS / Inno temp exes)
                bool anyChildAlive = false;
                for (DWORD pid : trackedPids) {
                    if (pid != rootPid && isProcessAliveByPid(pid)) {
                        anyChildAlive = true;
                        break;
                    }
                }
                if (!anyChildAlive) break;
                Sleep(300);
            }
        }
        if (GetTickCount64() >= deadline) {
            res.timedOut = true;
        }
        CloseHandle(sei.hProcess);
    }

    res.stillInstalled = isAppStillPresent(app);
    res.success = !res.stillInstalled || (!res.timedOut && res.exitCode == 0);
    return res;
}

// ─────────────────────────────────────────────────────────────────────────────
// OS Utility Actions
// ─────────────────────────────────────────────────────────────────────────────

bool AppUninstallerEngine::openInstallFolder(const std::string& utf8Path, std::string& outError) {
    if (utf8Path.empty()) {
        outError = "Install path is empty";
        return false;
    }
    const std::wstring wPath = WinUtils::utf8ToWstring(utf8Path);
    std::error_code ec;
    if (!fs::exists(wPath, ec)) {
        outError = "Folder or file does not exist";
        return false;
    }
    if (fs::is_regular_file(wPath, ec)) {
        const std::wstring args = L"/select,\"" + wPath + L"\"";
        ShellExecuteW(nullptr, L"open", L"explorer.exe", args.c_str(), nullptr, SW_SHOWNORMAL);
    } else {
        ShellExecuteW(nullptr, L"open", wPath.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
    }
    return true;
}

bool AppUninstallerEngine::openRegistryKey(const std::string& fullKeyPath, std::string& outError) {
    if (fullKeyPath.empty()) {
        outError = "Registry key path is empty";
        return false;
    }
    std::wstring normalized = WinUtils::utf8ToWstring(fullKeyPath);
    if (normalized.rfind(L"HKLM\\", 0) == 0) {
        normalized = L"HKEY_LOCAL_MACHINE\\" + normalized.substr(5);
    } else if (normalized.rfind(L"HKCU\\", 0) == 0) {
        normalized = L"HKEY_CURRENT_USER\\" + normalized.substr(5);
    }
    const std::wstring lastKeyValue = L"Computer\\" + normalized;

    HKEY hRegedit = nullptr;
    DWORD disp = 0;
    const LONG rc = RegCreateKeyExW(
        HKEY_CURRENT_USER,
        L"Software\\Microsoft\\Windows\\CurrentVersion\\Applets\\Regedit",
        0, nullptr, 0, KEY_SET_VALUE, nullptr, &hRegedit, &disp);
    if (rc == ERROR_SUCCESS && hRegedit) {
        const DWORD bytes = static_cast<DWORD>((lastKeyValue.size() + 1) * sizeof(wchar_t));
        RegSetValueExW(hRegedit, L"LastKey", 0, REG_SZ,
                       reinterpret_cast<const BYTE*>(lastKeyValue.c_str()), bytes);
        RegCloseKey(hRegedit);
    }
    const HINSTANCE hInst = ShellExecuteW(nullptr, L"open", L"regedit.exe", nullptr, nullptr, SW_SHOWNORMAL);
    if (reinterpret_cast<intptr_t>(hInst) <= 32) {
        outError = "Failed to launch Registry Editor";
        return false;
    }
    return true;
}

bool AppUninstallerEngine::searchOnline(const std::string& name, const std::string& publisher, std::string& outError) {
    if (name.empty()) {
        outError = "App name is empty";
        return false;
    }
    const std::wstring url = buildOnlineSearchUrl(name, publisher);
    const HINSTANCE hInst = ShellExecuteW(nullptr, L"open", url.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
    if (reinterpret_cast<intptr_t>(hInst) <= 32) {
        outError = "Failed to open browser";
        return false;
    }
    return true;
}

bool AppUninstallerEngine::openBackupFolder(std::string& outError) {
    const std::wstring dir = getBackupDirectory();
    std::error_code ec;
    fs::create_directories(dir, ec);
    if (ec) {
        outError = ec.message();
        return false;
    }
    ShellExecuteW(nullptr, L"open", dir.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
    return true;
}

bool AppUninstallerEngine::scheduleDeleteOnReboot(const std::string& utf8Path, std::string& outError) {
    const std::wstring wPath = WinUtils::utf8ToWstring(utf8Path);
    if (isProtectedPath(wPath)) {
        outError = "Refusing to schedule protected path";
        return false;
    }
    if (!MoveFileExW(wPath.c_str(), nullptr, MOVEFILE_DELAY_UNTIL_REBOOT)) {
        const DWORD err = GetLastError();
        outError = "MoveFileExW failed (error " + std::to_string(err) + ", admin privileges may be required)";
        return false;
    }
    return true;
}

bool AppUninstallerEngine::removeBrokenEntry(const std::string& appId,
                                             std::string& outBackupPath,
                                             std::string& outError) {
    InstalledAppItem app;
    if (!findAppById(appId, app)) {
        outError = "App entry not found";
        return false;
    }
    if (app.source != "win32") {
        outError = "Only Win32 registry entries can be removed directly";
        return false;
    }
    LeftoverItem regItem;
    regItem.id = "reg:" + app.registryHive + ":" + app.registryView + ":" + app.registryKeyPath;
    regItem.kind = "reg_key";
    regItem.category = "registry";
    regItem.path = app.registryHive + "\\" + app.registryKeyPath;
    regItem.registryView = app.registryView;
    regItem.confidence = "high";
    regItem.reason = "uninstall_key";
    regItem.defaultSelected = true;

    const auto cleanup = cleanupLeftovers({regItem}, true, true);
    outBackupPath = cleanup.backupRegPath;
    if (cleanup.deletedCount == 1) {
        invalidateCache();
        return true;
    }
    outError = cleanup.items.empty() ? "Failed to delete registry entry" : cleanup.items.front().error;
    return false;
}

bool AppUninstallerEngine::exportReport(const std::vector<InstalledAppItem>& apps,
                                        const std::string& format,
                                        std::string& outFilePath,
                                        std::string& outError) {
    const bool isHtml = (toLowerAscii(format) == "html");
    const std::string content = isHtml ? formatAppsAsHtml(apps) : formatAppsAsCsv(apps);
    const std::wstring dir = getBackupDirectory();
    std::error_code ec;
    fs::create_directories(dir, ec);
    if (ec) {
        outError = ec.message();
        return false;
    }

    auto now = std::chrono::system_clock::now();
    const std::time_t tt = std::chrono::system_clock::to_time_t(now);
    std::tm tmBuf{};
    localtime_s(&tmBuf, &tt);
    std::ostringstream fname;
    fname << "installed_apps_"
          << std::setw(4) << std::setfill('0') << (tmBuf.tm_year + 1900)
          << std::setw(2) << std::setfill('0') << (tmBuf.tm_mon + 1)
          << std::setw(2) << std::setfill('0') << tmBuf.tm_mday << "_"
          << std::setw(2) << std::setfill('0') << tmBuf.tm_hour
          << std::setw(2) << std::setfill('0') << tmBuf.tm_min
          << std::setw(2) << std::setfill('0') << tmBuf.tm_sec
          << (isHtml ? ".html" : ".csv");

    const fs::path target = fs::path(dir) / WinUtils::utf8ToWstring(fname.str());
    std::ofstream ofs(target, std::ios::binary | std::ios::trunc);
    if (!ofs) {
        outError = "Failed to open export file for writing";
        return false;
    }
    ofs.write(content.data(), static_cast<std::streamsize>(content.size()));
    ofs.close();
    outFilePath = WinUtils::pathToUtf8(target);
    return true;
}

nlohmann::json AppUninstallerEngine::batchGetIcons(const nlohmann::json& items) {
    nlohmann::json icons = nlohmann::json::object();
    if (!items.is_array()) return icons;

    std::unordered_map<std::string, InstalledAppItem> byId;
    {
        std::lock_guard<std::mutex> lock(m_cacheMutex);
        for (const auto& app : m_cachedApps) {
            byId[app.id] = app;
        }
    }

    size_t count = 0;
    for (const auto& idVal : items) {
        if (++count > 48) break;
        if (!idVal.is_string()) continue;
        const std::string id = idVal.get<std::string>();
        auto it = byId.find(id);
        if (it == byId.end()) continue;
        const std::string iconPath = resolveEffectiveIconPath(it->second);
        if (iconPath.empty()) continue;
        const std::string dataUri = WinUtils::getFileTypeIconBase64(
            L".exe", false, WinUtils::utf8ToWstring(iconPath));
        if (!dataUri.empty()) {
            icons[id] = dataUri;
        }
    }
    return icons;
}

// ─────────────────────────────────────────────────────────────────────────────
// JSON Serialization
// ─────────────────────────────────────────────────────────────────────────────

nlohmann::json AppUninstallerEngine::appToJson(const InstalledAppItem& a) {
    return {
        {"id", a.id},
        {"source", a.source},
        {"name", a.name},
        {"publisher", a.publisher},
        {"version", a.version},
        {"installDate", a.installDate},
        {"installTimestamp", a.installTimestamp},
        {"estimatedSizeBytes", a.estimatedSizeBytes},
        {"sizeComputed", a.sizeComputed},
        {"arch", a.arch},
        {"installLocation", a.installLocation},
        {"displayIcon", a.displayIcon},
        {"uninstallString", a.uninstallString},
        {"quietUninstallString", a.quietUninstallString},
        {"urlInfoAbout", a.urlInfoAbout},
        {"helpLink", a.helpLink},
        {"registryHive", a.registryHive},
        {"registryView", a.registryView},
        {"registryKeyPath", a.registryKeyPath},
        {"registrySubkey", a.registrySubkey},
        {"packageFullName", a.packageFullName},
        {"packageFamilyName", a.packageFamilyName},
        {"isSystemComponent", a.isSystemComponent},
        {"isUpdate", a.isUpdate},
        {"isOrphaned", a.isOrphaned},
        {"canQuietUninstall", a.canQuietUninstall},
        {"isNonRemovable", a.isNonRemovable},
        {"requiresAdmin", a.requiresAdmin},
        {"hasTrace", a.hasTrace},
        {"traceId", a.traceId},
    };
}

nlohmann::json AppUninstallerEngine::appsToJson(const std::vector<InstalledAppItem>& items) {
    nlohmann::json arr = nlohmann::json::array();
    for (const auto& a : items) arr.push_back(appToJson(a));
    return arr;
}

nlohmann::json AppUninstallerEngine::leftoverToJson(const LeftoverItem& l) {
    return {
        {"id", l.id},
        {"kind", l.kind},
        {"category", l.category},
        {"path", l.path},
        {"valueName", l.valueName},
        {"registryView", l.registryView},
        {"sizeBytes", l.sizeBytes},
        {"confidence", l.confidence},
        {"reason", l.reason},
        {"defaultSelected", l.defaultSelected},
        {"requiresAdmin", l.requiresAdmin},
    };
}

nlohmann::json AppUninstallerEngine::scanResultToJson(const LeftoverScanResult& res) {
    nlohmann::json arr = nlohmann::json::array();
    for (const auto& l : res.items) arr.push_back(leftoverToJson(l));
    return {
        {"appId", res.appId},
        {"appName", res.appName},
        {"elapsedMs", res.elapsedMs},
        {"totalBytes", res.totalBytes},
        {"usedSearchIndex", res.usedSearchIndex},
        {"hasTrace", res.hasTrace},
        {"traceItemCount", res.traceItemCount},
        {"items", std::move(arr)},
    };
}

nlohmann::json AppUninstallerEngine::cleanupResultToJson(const CleanupResult& res) {
    nlohmann::json arr = nlohmann::json::array();
    for (const auto& item : res.items) {
        nlohmann::json procs = nlohmann::json::array();
        for (const auto& p : item.lockedBy) {
            procs.push_back({
                {"pid", p.pid},
                {"exeName", p.exeName},
                {"displayName", p.displayName},
                {"risk", p.risk},
            });
        }
        arr.push_back({
            {"id", item.id},
            {"path", item.path},
            {"kind", item.kind},
            {"status", item.status},
            {"freedBytes", item.freedBytes},
            {"error", item.error},
            {"lockedBy", std::move(procs)},
        });
    }
    return {
        {"deletedCount", res.deletedCount},
        {"lockedCount", res.lockedCount},
        {"failedCount", res.failedCount},
        {"skippedCount", res.skippedCount},
        {"freedBytes", res.freedBytes},
        {"backupRegPath", res.backupRegPath},
        {"items", std::move(arr)},
    };
}

nlohmann::json AppUninstallerEngine::uninstallResultToJson(const UninstallRunResult& res) {
    return {
        {"success", res.success},
        {"cancelled", res.cancelled},
        {"timedOut", res.timedOut},
        {"usedQuiet", res.usedQuiet},
        {"isMsix", res.isMsix},
        {"stillInstalled", res.stillInstalled},
        {"exitCode", res.exitCode},
        {"error", res.error},
    };
}

bool AppUninstallerEngine::leftoverFromJson(const nlohmann::json& obj, LeftoverItem& out) {
    if (!obj.is_object()) return false;
    out.id = obj.value("id", std::string{});
    out.kind = obj.value("kind", std::string{});
    out.category = obj.value("category", std::string{});
    out.path = obj.value("path", std::string{});
    out.valueName = obj.value("valueName", std::string{});
    out.registryView = obj.value("registryView", std::string{});
    out.sizeBytes = obj.value("sizeBytes", uint64_t{0});
    out.confidence = obj.value("confidence", std::string{});
    out.reason = obj.value("reason", std::string{});
    out.defaultSelected = obj.value("defaultSelected", false);
    out.requiresAdmin = obj.value("requiresAdmin", false);
    return !out.kind.empty() && !out.path.empty();
}

}  // namespace tools3000::core
