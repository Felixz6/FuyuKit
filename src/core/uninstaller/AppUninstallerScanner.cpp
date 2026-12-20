// ─────────────────────────────────────────────────────────────────────────────
// AppUninstallerScanner.cpp — 残留扫描、UTF-16LE .reg 备份与回收站安全清理
// ─────────────────────────────────────────────────────────────────────────────

#include "core/uninstaller/AppUninstallerEngine.h"
#include "core/uninstaller/AppUninstallerMonitor.h"

#include "core/logger/Logger.h"
#include "core/utils/FileLocksmithEngine.h"
#include "core/utils/WinUtils.h"

#include <windows.h>
#include <objbase.h>
#include <shellapi.h>
#include <shlobj.h>
#include <shobjidl.h>
#include <taskschd.h>
#include <wrl/client.h>

#pragma comment(lib, "taskschd.lib")

#include <algorithm>
#include <chrono>
#include <cwctype>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <sstream>
#include <unordered_set>

namespace fs = std::filesystem;

namespace tools3000::core {

namespace {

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

std::wstring getKnownFolderW(REFKNOWNFOLDERID id) {
    PWSTR raw = nullptr;
    if (FAILED(SHGetKnownFolderPath(id, 0, nullptr, &raw)) || !raw) return {};
    std::wstring res(raw);
    CoTaskMemFree(raw);
    return res;
}

uint64_t measurePathSize(const fs::path& p, uint32_t maxEntries = 20000) {
    std::error_code ec;
    if (!fs::exists(p, ec)) return 0;
    if (fs::is_regular_file(p, ec)) {
        const auto sz = fs::file_size(p, ec);
        return ec ? 0 : static_cast<uint64_t>(sz);
    }
    if (!fs::is_directory(p, ec)) return 0;
    uint64_t total = 0;
    uint32_t seen = 0;
    for (fs::recursive_directory_iterator it(p, fs::directory_options::skip_permission_denied, ec), end;
         it != end; it.increment(ec)) {
        if (ec) {
            ec.clear();
            continue;
        }
        if (++seen > maxEntries) break;
        const DWORD attrs = GetFileAttributesW(it->path().c_str());
        if (attrs != INVALID_FILE_ATTRIBUTES && (attrs & FILE_ATTRIBUTE_REPARSE_POINT)) {
            it.disable_recursion_pending();
            continue;
        }
        std::error_code fEc;
        if (it->is_regular_file(fEc)) {
            const auto sz = it->file_size(fEc);
            if (!fEc) total += static_cast<uint64_t>(sz);
        }
    }
    return total;
}

bool startsWithPathPrefix(const std::wstring& valueNorm, const std::wstring& installLocNorm) {
    if (installLocNorm.size() < 4 || valueNorm.empty()) return false;
    // Strip leading quote or cmd prefixes
    std::wstring hay = valueNorm;
    if (hay.rfind(L"\"", 0) == 0) hay = hay.substr(1);
    const size_t hit = hay.find(installLocNorm);
    if (hit == std::wstring::npos) return false;
    const size_t end = hit + installLocNorm.size();
    const bool rightOk = (end == hay.size() || hay[end] == L'\\' || hay[end] == L'"' || hay[end] == L' ' || hay[end] == L',');
    const bool leftOk = (hit == 0 || hay[hit - 1] == L'\\' || hay[hit - 1] == L'"' || hay[hit - 1] == L' ' || hay[hit - 1] == L'=');
    return leftOk && rightOk;
}

std::vector<std::wstring> buildCandidateNameVariants(const InstalledAppItem& app) {
    std::vector<std::wstring> names;
    auto pushUnique = [&names](std::wstring s) {
        s = trimW(s);
        if (s.size() < 3) return;
        const std::wstring low = toLowerW(s);
        if (AppUninstallerEngine::isGenericVendorToken(low)) return;
        for (const auto& existing : names) {
            if (toLowerW(existing) == low) return;
        }
        names.push_back(std::move(s));
    };

    const std::wstring full = WinUtils::utf8ToWstring(app.name);
    pushUnique(full);

    // Strip parenthetical info and trailing version numbers ("Foo Bar 2.1 (x64)" -> "Foo Bar")
    std::wstring stripped = full;
    const size_t paren = stripped.find(L'(');
    if (paren != std::wstring::npos && paren >= 3) stripped = trimW(stripped.substr(0, paren));
    while (!stripped.empty() &&
           (std::iswdigit(stripped.back()) || stripped.back() == L'.' ||
            stripped.back() == L' ' || stripped.back() == L'-' || stripped.back() == L'_')) {
        stripped.pop_back();
    }
    pushUnique(stripped);

    if (!app.installLocation.empty()) {
        fs::path loc(WinUtils::utf8ToWstring(app.installLocation));
        pushUnique(loc.filename().wstring());
    }
    return names;
}

std::vector<std::wstring> buildVendorVariants(const InstalledAppItem& app) {
    std::vector<std::wstring> out;
    const std::wstring pub = trimW(WinUtils::utf8ToWstring(app.publisher));
    if (pub.size() < 3) return out;
    if (!AppUninstallerEngine::isGenericVendorToken(pub)) {
        out.push_back(pub);
    }
    // Strip trailing corporate suffixes ("Acme Inc." -> "Acme")
    std::wstring low = toLowerW(pub);
    for (const wchar_t* suffix : {L" corporation", L" corp.", L" corp", L" inc.", L" inc",
                                  L" llc", L" ltd.", L" ltd", L" gmbh", L" co., ltd.", L" software"}) {
        const size_t sLen = wcslen(suffix);
        if (low.size() > sLen + 2 && low.compare(low.size() - sLen, sLen, suffix) == 0) {
            std::wstring shortName = trimW(pub.substr(0, pub.size() - sLen));
            if (shortName.size() >= 3 && !AppUninstallerEngine::isGenericVendorToken(shortName)) {
                out.push_back(std::move(shortName));
            }
            break;
        }
    }
    return out;
}

std::wstring resolveShortcutTarget(const std::wstring& lnkPath) {
    Microsoft::WRL::ComPtr<IShellLinkW> shellLink;
    if (FAILED(CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER,
                                IID_PPV_ARGS(&shellLink))) || !shellLink) {
        return {};
    }
    Microsoft::WRL::ComPtr<IPersistFile> persistFile;
    if (FAILED(shellLink.As(&persistFile)) || !persistFile) return {};
    if (FAILED(persistFile->Load(lnkPath.c_str(), STGM_READ))) return {};
    wchar_t target[MAX_PATH * 2]{};
    if (FAILED(shellLink->GetPath(target, static_cast<int>(std::size(target)), nullptr, SLGP_RAWPATH))) {
        return {};
    }
    return expandEnvW(target);
}

void writeUtf16LeLine(std::string& outBytes, const std::string& utf8Line) {
    const std::wstring w = WinUtils::utf8ToWstring(utf8Line + "\r\n");
    outBytes.append(reinterpret_cast<const char*>(w.data()), w.size() * sizeof(wchar_t));
}

void dumpRegKeyRecursive(HKEY hRoot,
                         const std::wstring& hivePrefix,
                         const std::wstring& subKey,
                         REGSAM viewFlag,
                         std::string& outUtf16Bytes,
                         uint32_t depth = 0) {
    if (depth > 8) return;
    HKEY hKey = nullptr;
    if (RegOpenKeyExW(hRoot, subKey.c_str(), 0, KEY_READ | viewFlag, &hKey) != ERROR_SUCCESS) {
        return;
    }

    writeUtf16LeLine(outUtf16Bytes, "[" + WinUtils::wstringToUtf8(hivePrefix + L"\\" + subKey) + "]");

    DWORD maxValName = 256;
    DWORD maxValData = 4096;
    DWORD valCount = 0;
    DWORD subCount = 0;
    DWORD maxSubLen = 256;
    RegQueryInfoKeyW(hKey, nullptr, nullptr, nullptr, &subCount, &maxSubLen,
                     nullptr, &valCount, &maxValName, &maxValData, nullptr, nullptr);

    std::wstring nameBuf(std::max<DWORD>(maxValName + 2, 512), L'\0');
    std::vector<uint8_t> dataBuf(std::min<DWORD>(std::max<DWORD>(maxValData + 4, 512), 1024 * 1024));

    for (DWORD i = 0; i < valCount; ++i) {
        DWORD nLen = static_cast<DWORD>(nameBuf.size());
        DWORD dLen = static_cast<DWORD>(dataBuf.size());
        DWORD type = 0;
        const LONG rc = RegEnumValueW(hKey, i, nameBuf.data(), &nLen, nullptr, &type, dataBuf.data(), &dLen);
        if (rc != ERROR_SUCCESS) continue;

        const std::wstring vName(nameBuf.data(), nLen);
        const std::string lhs = vName.empty()
            ? "@"
            : ("\"" + AppUninstallerEngine::escapeRegString(vName) + "\"");

        if (type == REG_SZ) {
            std::wstring valW(reinterpret_cast<const wchar_t*>(dataBuf.data()), dLen / sizeof(wchar_t));
            while (!valW.empty() && valW.back() == L'\0') valW.pop_back();
            writeUtf16LeLine(outUtf16Bytes, lhs + "=\"" + AppUninstallerEngine::escapeRegString(valW) + "\"");
        } else if (type == REG_DWORD && dLen == sizeof(DWORD)) {
            DWORD val = 0;
            memcpy(&val, dataBuf.data(), sizeof(DWORD));
            writeUtf16LeLine(outUtf16Bytes, lhs + "=" + AppUninstallerEngine::formatRegDword(val));
        } else if (type == REG_EXPAND_SZ) {
            writeUtf16LeLine(outUtf16Bytes, lhs + "=" + AppUninstallerEngine::formatRegBinary("hex(2)", dataBuf.data(), dLen));
        } else if (type == REG_MULTI_SZ) {
            writeUtf16LeLine(outUtf16Bytes, lhs + "=" + AppUninstallerEngine::formatRegBinary("hex(7)", dataBuf.data(), dLen));
        } else if (type == REG_QWORD) {
            writeUtf16LeLine(outUtf16Bytes, lhs + "=" + AppUninstallerEngine::formatRegBinary("hex(b)", dataBuf.data(), dLen));
        } else {
            writeUtf16LeLine(outUtf16Bytes, lhs + "=" + AppUninstallerEngine::formatRegBinary("hex", dataBuf.data(), dLen));
        }
    }
    writeUtf16LeLine(outUtf16Bytes, "");

    std::wstring subBuf(std::max<DWORD>(maxSubLen + 2, 512), L'\0');
    for (DWORD i = 0; i < subCount; ++i) {
        DWORD sLen = static_cast<DWORD>(subBuf.size());
        if (RegEnumKeyExW(hKey, i, subBuf.data(), &sLen, nullptr, nullptr, nullptr, nullptr) == ERROR_SUCCESS) {
            dumpRegKeyRecursive(hRoot, hivePrefix, subKey + L"\\" + std::wstring(subBuf.data(), sLen),
                                viewFlag, outUtf16Bytes, depth + 1);
        }
    }
    RegCloseKey(hKey);
}

void dumpSingleRegValue(HKEY hRoot,
                        const std::wstring& hivePrefix,
                        const std::wstring& subKey,
                        const std::wstring& valueName,
                        REGSAM viewFlag,
                        std::string& outUtf16Bytes) {
    HKEY hKey = nullptr;
    if (RegOpenKeyExW(hRoot, subKey.c_str(), 0, KEY_READ | viewFlag, &hKey) != ERROR_SUCCESS) return;
    DWORD type = 0;
    DWORD bytes = 0;
    if (RegQueryValueExW(hKey, valueName.c_str(), nullptr, &type, nullptr, &bytes) != ERROR_SUCCESS || bytes > 1024 * 1024) {
        RegCloseKey(hKey);
        return;
    }
    std::vector<uint8_t> dataBuf(std::max<DWORD>(bytes, 2));
    if (RegQueryValueExW(hKey, valueName.c_str(), nullptr, &type, dataBuf.data(), &bytes) == ERROR_SUCCESS) {
        writeUtf16LeLine(outUtf16Bytes, "[" + WinUtils::wstringToUtf8(hivePrefix + L"\\" + subKey) + "]");
        const std::string lhs = valueName.empty() ? "@" : ("\"" + AppUninstallerEngine::escapeRegString(valueName) + "\"");
        if (type == REG_SZ) {
            std::wstring valW(reinterpret_cast<const wchar_t*>(dataBuf.data()), bytes / sizeof(wchar_t));
            while (!valW.empty() && valW.back() == L'\0') valW.pop_back();
            writeUtf16LeLine(outUtf16Bytes, lhs + "=\"" + AppUninstallerEngine::escapeRegString(valW) + "\"");
        } else if (type == REG_DWORD && bytes == sizeof(DWORD)) {
            DWORD val = 0;
            memcpy(&val, dataBuf.data(), sizeof(DWORD));
            writeUtf16LeLine(outUtf16Bytes, lhs + "=" + AppUninstallerEngine::formatRegDword(val));
        } else if (type == REG_EXPAND_SZ) {
            writeUtf16LeLine(outUtf16Bytes, lhs + "=" + AppUninstallerEngine::formatRegBinary("hex(2)", dataBuf.data(), bytes));
        } else {
            writeUtf16LeLine(outUtf16Bytes, lhs + "=" + AppUninstallerEngine::formatRegBinary("hex", dataBuf.data(), bytes));
        }
        writeUtf16LeLine(outUtf16Bytes, "");
    }
    RegCloseKey(hKey);
}

bool deleteFileWithOptionalRecycle(const std::wstring& pathW, bool useRecycleBin, std::string& outError) {
    std::error_code ec;
    if (!fs::exists(pathW, ec)) return true;

    if (useRecycleBin) {
        Microsoft::WRL::ComPtr<IFileOperation> fileOp;
        HRESULT hr = CoCreateInstance(CLSID_FileOperation, nullptr, CLSCTX_ALL, IID_PPV_ARGS(&fileOp));
        if (SUCCEEDED(hr) && fileOp) {
            fileOp->SetOperationFlags(FOF_ALLOWUNDO | FOF_NOCONFIRMATION | FOF_NOERRORUI | FOF_SILENT | FOFX_RECYCLEONDELETE);
            Microsoft::WRL::ComPtr<IShellItem> item;
            hr = SHCreateItemFromParsingName(pathW.c_str(), nullptr, IID_PPV_ARGS(&item));
            if (SUCCEEDED(hr) && item) {
                hr = fileOp->DeleteItem(item.Get(), nullptr);
                if (SUCCEEDED(hr)) {
                    hr = fileOp->PerformOperations();
                    BOOL aborted = FALSE;
                    fileOp->GetAnyOperationsAborted(&aborted);
                    if (SUCCEEDED(hr) && !aborted && !fs::exists(pathW, ec)) {
                        return true;
                    }
                    if (aborted) {
                        outError = "Recycle Bin operation aborted or blocked";
                        return false;
                    }
                    outError = "Failed to move item to Recycle Bin (hr=" + std::to_string(hr) + ")";
                    return false;
                }
            }
        }
        // If COM IFileOperation failed before executing, fall back cleanly to error so user sees real cause
        outError = "Recycle Bin API unavailable for this item";
        return false;
    }

    // Permanent delete: clear read-only attributes first
    auto clearRo = [](const fs::path& p) {
        const DWORD attrs = GetFileAttributesW(p.c_str());
        if (attrs != INVALID_FILE_ATTRIBUTES && (attrs & FILE_ATTRIBUTE_READONLY)) {
            SetFileAttributesW(p.c_str(), attrs & ~FILE_ATTRIBUTE_READONLY);
        }
    };
    if (fs::is_directory(pathW, ec)) {
        for (fs::recursive_directory_iterator it(pathW, fs::directory_options::skip_permission_denied, ec), end;
             it != end; it.increment(ec)) {
            if (ec) {
                ec.clear();
                continue;
            }
            const DWORD attrs = GetFileAttributesW(it->path().c_str());
            if (attrs != INVALID_FILE_ATTRIBUTES && (attrs & FILE_ATTRIBUTE_REPARSE_POINT)) {
                it.disable_recursion_pending();
            }
            clearRo(it->path());
        }
        clearRo(pathW);
        ec.clear();
        fs::remove_all(pathW, ec);
    } else {
        clearRo(pathW);
        fs::remove(pathW, ec);
    }
    if (ec || fs::exists(pathW, ec)) {
        outError = ec ? ec.message() : "Item could not be deleted";
        return false;
    }
    return true;
}

bool deleteWindowsService(const std::string& serviceName, std::string& outError) {
    if (serviceName.empty()) {
        outError = "Empty service name";
        return false;
    }
    SC_HANDLE scm = OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CONNECT);
    if (!scm) {
        outError = "Cannot open Service Control Manager (admin privileges required)";
        return false;
    }
    const std::wstring svcW = WinUtils::utf8ToWstring(serviceName);
    SC_HANDLE svc = OpenServiceW(scm, svcW.c_str(), SERVICE_STOP | SERVICE_QUERY_STATUS | DELETE);
    if (!svc) {
        const DWORD err = GetLastError();
        CloseServiceHandle(scm);
        outError = "OpenServiceW failed (error " + std::to_string(err) + ")";
        return false;
    }
    SERVICE_STATUS st{};
    ControlService(svc, SERVICE_CONTROL_STOP, &st);
    const BOOL ok = DeleteService(svc);
    const DWORD err = GetLastError();
    CloseServiceHandle(svc);
    CloseServiceHandle(scm);
    if (!ok) {
        outError = "DeleteService failed (error " + std::to_string(err) + ")";
        return false;
    }
    return true;
}

bool scheduledTaskExists(const std::wstring& fullTask) {
    const size_t lastSlash = fullTask.find_last_of(L'\\');
    if (lastSlash == std::wstring::npos || lastSlash + 1 >= fullTask.size()) return false;
    const std::wstring folderStr = (lastSlash == 0) ? L"\\" : fullTask.substr(0, lastSlash);
    const std::wstring taskName = fullTask.substr(lastSlash + 1);
    Microsoft::WRL::ComPtr<ITaskService> taskSvc;
    if (FAILED(CoCreateInstance(CLSID_TaskScheduler, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&taskSvc))) || !taskSvc) {
        return false;
    }
    VARIANT emptyVar{};
    VariantInit(&emptyVar);
    if (FAILED(taskSvc->Connect(emptyVar, emptyVar, emptyVar, emptyVar))) return false;
    Microsoft::WRL::ComPtr<ITaskFolder> folder;
    BSTR fBstr = SysAllocString(folderStr.c_str());
    BSTR nBstr = SysAllocString(taskName.c_str());
    bool exists = false;
    if (fBstr && nBstr && SUCCEEDED(taskSvc->GetFolder(fBstr, &folder)) && folder) {
        Microsoft::WRL::ComPtr<IRegisteredTask> task;
        if (SUCCEEDED(folder->GetTask(nBstr, &task)) && task) exists = true;
    }
    if (fBstr) SysFreeString(fBstr);
    if (nBstr) SysFreeString(nBstr);
    return exists;
}

std::vector<LockedProcessBrief> probeLocks(const std::wstring& targetPath) {
    std::vector<LockedProcessBrief> out;
    const auto scan = FileLocksmithEngine::scanTargetLocks(targetPath, 1500);
    for (const auto& p : scan.processes) {
        LockedProcessBrief brief;
        brief.pid = p.pid;
        brief.exeName = WinUtils::wstringToUtf8(p.exeName);
        brief.displayName = WinUtils::wstringToUtf8(p.displayName);
        if (p.risk == LockProcessRisk::Explorer) brief.risk = "explorer";
        else if (p.risk == LockProcessRisk::CriticalSystem) brief.risk = "critical";
        else brief.risk = "normal";
        out.push_back(std::move(brief));
    }
    return out;
}

}  // namespace

// ─────────────────────────────────────────────────────────────────────────────
// Registry Path & Backup Helpers
// ─────────────────────────────────────────────────────────────────────────────

std::wstring AppUninstallerEngine::getBackupDirectory() {
    return (WinUtils::getAppDataDirectory() / L"uninstaller_backups").wstring();
}

bool AppUninstallerEngine::parseFullRegistryPath(std::wstring_view fullPath,
                                                 void*& outRootKey,
                                                 std::wstring& outHiveName,
                                                 std::wstring& outSubKey) {
    std::wstring norm = trimW(fullPath);
    std::replace(norm.begin(), norm.end(), L'/', L'\\');
    const size_t slash = norm.find(L'\\');
    if (slash == std::wstring::npos) return false;
    const std::wstring hiveLow = toLowerW(norm.substr(0, slash));
    outSubKey = norm.substr(slash + 1);
    while (!outSubKey.empty() && outSubKey.back() == L'\\') outSubKey.pop_back();
    if (outSubKey.empty()) return false;

    if (hiveLow == L"hklm" || hiveLow == L"hkey_local_machine") {
        outRootKey = HKEY_LOCAL_MACHINE;
        outHiveName = L"HKEY_LOCAL_MACHINE";
        return true;
    }
    if (hiveLow == L"hkcu" || hiveLow == L"hkey_current_user") {
        outRootKey = HKEY_CURRENT_USER;
        outHiveName = L"HKEY_CURRENT_USER";
        return true;
    }
    if (hiveLow == L"hkcr" || hiveLow == L"hkey_classes_root") {
        outRootKey = HKEY_CLASSES_ROOT;
        outHiveName = L"HKEY_CLASSES_ROOT";
        return true;
    }
    return false;
}

bool AppUninstallerEngine::writeRegBackupFile(const std::vector<LeftoverItem>& regItems,
                                              std::wstring_view label,
                                              std::string& outFilePath,
                                              std::string& outError) {
    if (regItems.empty()) return true;

    std::string utf16Bytes;
    // UTF-16LE BOM
    utf16Bytes.push_back(static_cast<char>(0xFF));
    utf16Bytes.push_back(static_cast<char>(0xFE));
    writeUtf16LeLine(utf16Bytes, "Windows Registry Editor Version 5.00");
    writeUtf16LeLine(utf16Bytes, "");

    for (const auto& item : regItems) {
        void* rawRoot = nullptr;
        std::wstring hiveName, subKey;
        if (!parseFullRegistryPath(WinUtils::utf8ToWstring(item.path), rawRoot, hiveName, subKey)) {
            continue;
        }
        HKEY hRoot = static_cast<HKEY>(rawRoot);
        REGSAM view = (item.registryView == "32") ? KEY_WOW64_32KEY : KEY_WOW64_64KEY;
        if (item.kind == "reg_key") {
            dumpRegKeyRecursive(hRoot, hiveName, subKey, view, utf16Bytes);
        } else if (item.kind == "reg_value") {
            dumpSingleRegValue(hRoot, hiveName, subKey, WinUtils::utf8ToWstring(item.valueName), view, utf16Bytes);
        }
    }

    const std::wstring dir = getBackupDirectory();
    std::error_code ec;
    fs::create_directories(dir, ec);
    if (ec) {
        outError = ec.message();
        return false;
    }

    const auto now = std::chrono::system_clock::now();
    const std::time_t tt = std::chrono::system_clock::to_time_t(now);
    std::tm tmBuf{};
    localtime_s(&tmBuf, &tt);
    std::ostringstream fname;
    fname << sanitizeFilenameComponent(WinUtils::wstringToUtf8(std::wstring(label))) << "_"
          << std::setw(4) << std::setfill('0') << (tmBuf.tm_year + 1900)
          << std::setw(2) << std::setfill('0') << (tmBuf.tm_mon + 1)
          << std::setw(2) << std::setfill('0') << tmBuf.tm_mday << "_"
          << std::setw(2) << std::setfill('0') << tmBuf.tm_hour
          << std::setw(2) << std::setfill('0') << tmBuf.tm_min
          << std::setw(2) << std::setfill('0') << tmBuf.tm_sec
          << ".reg";

    const fs::path target = fs::path(dir) / WinUtils::utf8ToWstring(fname.str());
    std::ofstream ofs(target, std::ios::binary | std::ios::trunc);
    if (!ofs) {
        outError = "Failed to write registry backup file";
        return false;
    }
    ofs.write(utf16Bytes.data(), static_cast<std::streamsize>(utf16Bytes.size()));
    ofs.close();
    outFilePath = WinUtils::pathToUtf8(target);
    return true;
}

// ─────────────────────────────────────────────────────────────────────────────
// Leftover Scanner (Strict Zero-Service-Wake, High Precision)
// ─────────────────────────────────────────────────────────────────────────────

LeftoverScanResult AppUninstallerEngine::scanLeftoversById(const std::string& appId) {
    InstalledAppItem app;
    if (!findAppById(appId, app)) {
        LeftoverScanResult empty;
        empty.appId = appId;
        return empty;
    }
    return scanLeftovers(app);
}

LeftoverScanResult AppUninstallerEngine::scanLeftovers(const InstalledAppItem& app) {
    const auto startTick = GetTickCount64();
    const HRESULT comHr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    const bool comInited = SUCCEEDED(comHr);

    LeftoverScanResult result;
    result.appId = app.id;
    result.appName = app.name;
    result.usedSearchIndex = false; // Strictly honors DEMAND_START: never wakes FuyuKit_Service.exe

    std::unordered_set<std::wstring> seenPaths;
    std::unordered_set<std::wstring> seenRegItems;

    auto addFileLeftover = [&](const fs::path& p,
                               const std::string& kind,
                               const std::string& category,
                               const std::string& confidence,
                               const std::string& reason,
                               bool requiresAdmin) {
        if (confidence == "reject") return;
        const std::wstring norm = normalizeCmp(p.wstring());
        if (norm.empty() || isProtectedPath(p.wstring())) return;
        if (!seenPaths.insert(norm).second) return;
        std::error_code ec;
        if (!fs::exists(p, ec)) return;

        LeftoverItem item;
        item.id = kind + ":" + WinUtils::wstringToUtf8(norm);
        item.kind = kind;
        item.category = category;
        item.path = WinUtils::pathToUtf8(p);
        item.sizeBytes = measurePathSize(p);
        item.confidence = confidence;
        item.reason = reason;
        item.defaultSelected = (confidence == "high");
        item.requiresAdmin = requiresAdmin;
        result.totalBytes += item.sizeBytes;
        result.items.push_back(std::move(item));
    };

    auto addRegLeftover = [&](const std::wstring& fullKey,
                              const std::string& kind,
                              const std::string& category,
                              const std::string& valueName,
                              const std::string& regView,
                              const std::string& confidence,
                              const std::string& reason,
                              bool requiresAdmin) {
        if (confidence == "reject") return;
        if (kind == "reg_key" && isProtectedRegistryKey(fullKey)) return;
        const std::wstring dedupeKey = toLowerW(fullKey) + L"|" + WinUtils::utf8ToWstring(valueName) + L"|" + WinUtils::utf8ToWstring(regView);
        if (!seenRegItems.insert(dedupeKey).second) return;

        LeftoverItem item;
        item.id = kind + ":" + regView + ":" + WinUtils::wstringToUtf8(dedupeKey);
        item.kind = kind;
        item.category = category;
        item.path = WinUtils::wstringToUtf8(fullKey);
        item.valueName = valueName;
        item.registryView = regView;
        item.confidence = confidence;
        item.reason = reason;
        item.defaultSelected = (confidence == "high" && kind != "service");
        item.requiresAdmin = requiresAdmin;
        result.items.push_back(std::move(item));
    };

    const auto nameVariants = buildCandidateNameVariants(app);
    const auto vendorVariants = buildVendorVariants(app);
    const std::wstring installLocW = inferInstallDirectory(app);
    const std::wstring installLocNorm = normalizeCmp(installLocW);

    // 0. Merge exact Install Monitor trace entries first (defense-in-depth verified)
    std::unordered_set<std::string> seenSpecialIds;
    {
        InstallTraceRecord traceRec;
        if (AppUninstallerMonitor::findTraceForApp(app, traceRec)) {
            result.hasTrace = true;
            for (const auto& ti : traceRec.items) {
                if (ti.kind == "file" || ti.kind == "dir" || ti.kind == "shortcut") {
                    const std::wstring wPath = WinUtils::utf8ToWstring(ti.path);
                    if (wPath.empty() || isProtectedPath(wPath) || AppUninstallerMonitor::isNoisePath(wPath)) continue;
                    std::error_code ec;
                    if (!fs::exists(wPath, ec)) continue;
                    const std::wstring norm = normalizeCmp(wPath);
                    if (!seenPaths.insert(norm).second) continue;

                    LeftoverItem item = ti;
                    item.sizeBytes = measurePathSize(fs::path(wPath));
                    item.reason = "install_trace";
                    result.totalBytes += item.sizeBytes;
                    result.items.push_back(std::move(item));
                    ++result.traceItemCount;
                } else if (ti.kind == "reg_key") {
                    const std::wstring fullW = WinUtils::utf8ToWstring(ti.path);
                    if (isProtectedRegistryKey(fullW) || AppUninstallerMonitor::isNoiseRegistryKey(fullW)) continue;
                    void* rawRoot = nullptr;
                    std::wstring hiveName, subKey;
                    if (!parseFullRegistryPath(fullW, rawRoot, hiveName, subKey)) continue;
                    const REGSAM view = (ti.registryView == "32") ? KEY_WOW64_32KEY : KEY_WOW64_64KEY;
                    HKEY hKey = nullptr;
                    if (RegOpenKeyExW(static_cast<HKEY>(rawRoot), subKey.c_str(), 0, KEY_READ | view, &hKey) != ERROR_SUCCESS) continue;
                    RegCloseKey(hKey);
                    const std::wstring dedupeKey = toLowerW(fullW) + L"||" + WinUtils::utf8ToWstring(ti.registryView);
                    if (!seenRegItems.insert(dedupeKey).second) continue;
                    LeftoverItem item = ti;
                    item.reason = "install_trace";
                    result.items.push_back(std::move(item));
                    ++result.traceItemCount;
                } else if (ti.kind == "reg_value") {
                    const std::wstring fullW = WinUtils::utf8ToWstring(ti.path);
                    const std::wstring valW = WinUtils::utf8ToWstring(ti.valueName);
                    const std::wstring valLow = toLowerW(valW);
                    if (ti.valueName.empty() || valLow.find(L"fuyukit") != std::wstring::npos || valLow.find(L"tools3000") != std::wstring::npos) continue;
                    void* rawRoot = nullptr;
                    std::wstring hiveName, subKey;
                    if (!parseFullRegistryPath(fullW, rawRoot, hiveName, subKey)) continue;
                    const REGSAM view = (ti.registryView == "32") ? KEY_WOW64_32KEY : KEY_WOW64_64KEY;
                    HKEY hKey = nullptr;
                    if (RegOpenKeyExW(static_cast<HKEY>(rawRoot), subKey.c_str(), 0, KEY_READ | view, &hKey) != ERROR_SUCCESS) continue;
                    DWORD type = 0;
                    const LONG rc = RegQueryValueExW(hKey, valW.c_str(), nullptr, &type, nullptr, nullptr);
                    RegCloseKey(hKey);
                    if (rc != ERROR_SUCCESS) continue;
                    const std::wstring dedupeKey = toLowerW(fullW) + L"|" + valW + L"|" + WinUtils::utf8ToWstring(ti.registryView);
                    if (!seenRegItems.insert(dedupeKey).second) continue;
                    LeftoverItem item = ti;
                    item.reason = "install_trace";
                    result.items.push_back(std::move(item));
                    ++result.traceItemCount;
                } else if (ti.kind == "service") {
                    if (ti.valueName.empty()) continue;
                    const std::wstring subKey = L"SYSTEM\\CurrentControlSet\\Services\\" + WinUtils::utf8ToWstring(ti.valueName);
                    HKEY hKey = nullptr;
                    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, subKey.c_str(), 0, KEY_READ, &hKey) != ERROR_SUCCESS) continue;
                    RegCloseKey(hKey);
                    if (!seenSpecialIds.insert("svc:" + ti.valueName).second) continue;
                    const std::wstring dedupeKey = toLowerW(WinUtils::utf8ToWstring(ti.path)) + L"|" + WinUtils::utf8ToWstring(ti.valueName) + L"|64";
                    seenRegItems.insert(dedupeKey);
                    LeftoverItem item = ti;
                    item.defaultSelected = false;
                    item.reason = "install_trace";
                    result.items.push_back(std::move(item));
                    ++result.traceItemCount;
                } else if (ti.kind == "task") {
                    if (ti.valueName.empty()) continue;
                    if (!scheduledTaskExists(WinUtils::utf8ToWstring(ti.valueName))) continue;
                    if (!seenSpecialIds.insert("task:" + ti.valueName).second) continue;
                    LeftoverItem item = ti;
                    item.defaultSelected = false;
                    item.reason = "install_trace";
                    result.items.push_back(std::move(item));
                    ++result.traceItemCount;
                }
            }
        }
    }

    // 1. Uninstall registry key itself (if Win32 & still present)
    if (app.source == "win32" && !app.registryKeyPath.empty()) {
        HKEY root = (app.registryHive == "HKCU") ? HKEY_CURRENT_USER : HKEY_LOCAL_MACHINE;
        REGSAM view = (app.registryView == "32") ? KEY_WOW64_32KEY : KEY_WOW64_64KEY;
        const std::wstring subKeyW = WinUtils::utf8ToWstring(app.registryKeyPath);
        HKEY hTest = nullptr;
        if (RegOpenKeyExW(root, subKeyW.c_str(), 0, KEY_READ | view, &hTest) == ERROR_SUCCESS) {
            RegCloseKey(hTest);
            const std::wstring full = WinUtils::utf8ToWstring(app.registryHive + "\\" + app.registryKeyPath);
            addRegLeftover(full, "reg_key", "registry", "", app.registryView,
                           "high", "uninstall_key", app.registryHive == "HKLM");
        }
    }

    // 2. Exact InstallLocation
    if (!installLocW.empty() && !isProtectedPath(installLocW)) {
        std::error_code ec;
        if (fs::exists(installLocW, ec)) {
            const bool needAdmin = installLocNorm.find(L"\\program files") != std::wstring::npos ||
                                   installLocNorm.find(L"\\programdata") != std::wstring::npos;
            addFileLeftover(fs::path(installLocW), "dir", "install_dir",
                            "high", "exact_install_location", needAdmin);
        }
    }

    // 3. Standard AppData / ProgramData / Program Files roots (exact & vendor/product pairs)
    struct SearchDirSpec {
        std::wstring root;
        const char* category;
        bool requiresAdmin;
        bool allowFuzzy;
    };
    const SearchDirSpec fsRoots[] = {
        {getKnownFolderW(FOLDERID_RoamingAppData), "appdata_roaming", false, true},
        {getKnownFolderW(FOLDERID_LocalAppData),   "appdata_local",   false, true},
        {getKnownFolderW(FOLDERID_LocalAppDataLow),"appdata_locallow",false, true},
        {getKnownFolderW(FOLDERID_ProgramData),    "program_data",    true,  true},
        {getKnownFolderW(FOLDERID_ProgramFiles),   "program_files",   true,  false},
        {getKnownFolderW(FOLDERID_ProgramFilesX86),"program_files",   true,  false},
        {expandEnvW(L"%TEMP%"),                    "temp",            false, true},
    };

    for (const auto& sr : fsRoots) {
        if (sr.root.empty()) continue;
        std::error_code ec;
        fs::path rootPath(sr.root);
        if (!fs::is_directory(rootPath, ec)) continue;

        // Direct <root>\<Vendor>\<Product>
        for (const auto& v : vendorVariants) {
            fs::path vendorDir = rootPath / v;
            if (!fs::is_directory(vendorDir, ec)) continue;
            for (const auto& n : nameVariants) {
                fs::path candidate = vendorDir / n;
                if (fs::exists(candidate, ec)) {
                    const std::string conf = classifyLeftoverConfidence(app, n, false, false, true);
                    addFileLeftover(candidate, "dir", sr.category, conf, "exact_name_match", sr.requiresAdmin);
                }
            }
        }

        // Shallow scan of top-level entries inside rootPath
        int scanned = 0;
        for (const auto& entry : fs::directory_iterator(rootPath, fs::directory_options::skip_permission_denied, ec)) {
            if (ec || ++scanned > 1500) break;
            const std::wstring leaf = entry.path().filename().wstring();
            const std::wstring leafLow = toLowerW(leaf);
            if (isGenericVendorToken(leafLow)) continue;
            if (leafLow == L"fuyukit" || leafLow == L"tools3000") continue;

            for (const auto& n : nameVariants) {
                const bool exact = (leafLow == toLowerW(n));
                if (!exact && !sr.allowFuzzy) continue;
                const std::string conf = classifyLeftoverConfidence(app, leaf, false, false, false);
                if (conf == "reject") continue;
                if (!exact && conf == "high") continue;
                const std::string kind = entry.is_directory(ec) ? "dir" : "file";
                addFileLeftover(entry.path(), kind, sr.category, conf,
                                exact ? "exact_name_match" : "fuzzy_name_match", sr.requiresAdmin);
                break;
            }
        }
    }

    // 4. Start Menu & Desktop shortcuts (.lnk target match!)
    const std::pair<std::wstring, bool> shortcutRoots[] = {
        {getKnownFolderW(FOLDERID_Programs),       false},
        {getKnownFolderW(FOLDERID_CommonPrograms), true},
        {getKnownFolderW(FOLDERID_Desktop),        false},
        {getKnownFolderW(FOLDERID_PublicDesktop),  true},
    };
    for (const auto& [root, needAdmin] : shortcutRoots) {
        if (root.empty()) continue;
        std::error_code ec;
        if (!fs::is_directory(root, ec)) continue;
        int scanned = 0;
        for (fs::recursive_directory_iterator it(root, fs::directory_options::skip_permission_denied, ec), end;
             it != end; it.increment(ec)) {
            if (ec || ++scanned > 1200) {
                ec.clear();
                break;
            }
            if (it.depth() > 2) {
                it.disable_recursion_pending();
                continue;
            }
            const std::wstring ext = toLowerW(it->path().extension().wstring());
            if (ext != L".lnk") continue;
            const std::wstring stem = it->path().stem().wstring();
            bool matchedByTarget = false;
            if (!installLocNorm.empty()) {
                const std::wstring target = resolveShortcutTarget(it->path().wstring());
                if (!target.empty() && startsWithPathPrefix(normalizeCmp(target), installLocNorm)) {
                    matchedByTarget = true;
                }
            }
            if (matchedByTarget) {
                addFileLeftover(it->path(), "shortcut", "shortcuts", "high", "exact_path_ref", needAdmin);
            } else {
                const std::string conf = classifyLeftoverConfidence(app, stem, false, false, false);
                if (conf == "high" || conf == "medium") {
                    addFileLeftover(it->path(), "shortcut", "shortcuts",
                                    (conf == "high") ? "medium" : "low", "exact_name_match", needAdmin);
                }
            }
        }
    }

    // 5. Registry Software\<Vendor>\<Product> and Software\<Product>
    struct RegScanRoot {
        HKEY root;
        const wchar_t* hiveName;
        REGSAM view;
        const char* viewStr;
        const wchar_t* subBase;
        bool requiresAdmin;
    };
    const RegScanRoot regRoots[] = {
        {HKEY_CURRENT_USER,  L"HKCU", KEY_WOW64_64KEY, "64", L"Software", false},
        {HKEY_LOCAL_MACHINE, L"HKLM", KEY_WOW64_64KEY, "64", L"Software", true},
        {HKEY_LOCAL_MACHINE, L"HKLM", KEY_WOW64_32KEY, "32", L"Software", true},
    };
    for (const auto& rr : regRoots) {
        // Vendor\Product
        for (const auto& v : vendorVariants) {
            for (const auto& n : nameVariants) {
                const std::wstring rel = std::wstring(rr.subBase) + L"\\" + v + L"\\" + n;
                HKEY hKey = nullptr;
                if (RegOpenKeyExW(rr.root, rel.c_str(), 0, KEY_READ | rr.view, &hKey) == ERROR_SUCCESS) {
                    RegCloseKey(hKey);
                    const std::wstring full = std::wstring(rr.hiveName) + L"\\" + rel;
                    addRegLeftover(full, "reg_key", "registry", "", rr.viewStr,
                                   "high", "exact_name_match", rr.requiresAdmin);
                }
            }
        }
        // Direct Product subkey (only exact non-generic -> medium by default unless exact app name)
        for (const auto& n : nameVariants) {
            if (isGenericVendorToken(n)) continue;
            const std::wstring rel = std::wstring(rr.subBase) + L"\\" + n;
            HKEY hKey = nullptr;
            if (RegOpenKeyExW(rr.root, rel.c_str(), 0, KEY_READ | rr.view, &hKey) == ERROR_SUCCESS) {
                RegCloseKey(hKey);
                const std::wstring full = std::wstring(rr.hiveName) + L"\\" + rel;
                const bool exactFull = (toLowerW(n) == toLowerW(WinUtils::utf8ToWstring(app.name)));
                addRegLeftover(full, "reg_key", "registry", "", rr.viewStr,
                               exactFull ? "high" : "medium", "exact_name_match", rr.requiresAdmin);
            }
        }
    }

    // 6. InstallLocation-referencing entries: App Paths, Run/RunOnce, MuiCache, Services
    if (!installLocNorm.empty() && installLocNorm.size() >= 6) {
        // Run / RunOnce
        const std::pair<HKEY, const wchar_t*> runHives[] = {
            {HKEY_CURRENT_USER, L"HKCU"},
            {HKEY_LOCAL_MACHINE, L"HKLM"},
        };
        const wchar_t* runSubs[] = {
            L"Software\\Microsoft\\Windows\\CurrentVersion\\Run",
            L"Software\\Microsoft\\Windows\\CurrentVersion\\RunOnce",
        };
        for (const auto& [hRoot, hiveLabel] : runHives) {
            for (const wchar_t* sub : runSubs) {
                HKEY hRun = nullptr;
                if (RegOpenKeyExW(hRoot, sub, 0, KEY_READ, &hRun) != ERROR_SUCCESS) continue;
                DWORD i = 0;
                std::wstring vName(512, L'\0');
                std::vector<BYTE> data(4096);
                while (true) {
                    DWORD nLen = static_cast<DWORD>(vName.size());
                    DWORD dLen = static_cast<DWORD>(data.size());
                    DWORD type = 0;
                    if (RegEnumValueW(hRun, i++, vName.data(), &nLen, nullptr, &type, data.data(), &dLen) != ERROR_SUCCESS) break;
                    if (type != REG_SZ && type != REG_EXPAND_SZ) continue;
                    std::wstring valW(reinterpret_cast<const wchar_t*>(data.data()), dLen / sizeof(wchar_t));
                    while (!valW.empty() && valW.back() == L'\0') valW.pop_back();
                    if (startsWithPathPrefix(normalizeCmp(expandEnvW(valW)), installLocNorm)) {
                        const std::wstring full = std::wstring(hiveLabel) + L"\\" + sub;
                        addRegLeftover(full, "reg_value", "startup",
                                       WinUtils::wstringToUtf8(std::wstring(vName.data(), nLen)),
                                       "64", "high", "exact_path_ref", hRoot == HKEY_LOCAL_MACHINE);
                    }
                }
                RegCloseKey(hRun);
            }
        }

        // App Paths
        for (const auto& [hRoot, hiveLabel] : runHives) {
            const wchar_t* appPathsSub = L"Software\\Microsoft\\Windows\\CurrentVersion\\App Paths";
            HKEY hAp = nullptr;
            if (RegOpenKeyExW(hRoot, appPathsSub, 0, KEY_READ, &hAp) != ERROR_SUCCESS) continue;
            DWORD i = 0;
            std::wstring subBuf(256, L'\0');
            while (true) {
                DWORD sLen = static_cast<DWORD>(subBuf.size());
                if (RegEnumKeyExW(hAp, i++, subBuf.data(), &sLen, nullptr, nullptr, nullptr, nullptr) != ERROR_SUCCESS) break;
                const std::wstring subKey = std::wstring(appPathsSub) + L"\\" + std::wstring(subBuf.data(), sLen);
                HKEY hEntry = nullptr;
                if (RegOpenKeyExW(hRoot, subKey.c_str(), 0, KEY_READ, &hEntry) != ERROR_SUCCESS) continue;
                wchar_t valBuf[1024]{};
                DWORD bytes = sizeof(valBuf);
                DWORD type = 0;
                if (RegQueryValueExW(hEntry, nullptr, nullptr, &type, reinterpret_cast<LPBYTE>(valBuf), &bytes) == ERROR_SUCCESS &&
                    (type == REG_SZ || type == REG_EXPAND_SZ)) {
                    if (startsWithPathPrefix(normalizeCmp(expandEnvW(valBuf)), installLocNorm)) {
                        addRegLeftover(std::wstring(hiveLabel) + L"\\" + subKey,
                                       "reg_key", "app_paths", "", "64", "high", "exact_path_ref", hRoot == HKEY_LOCAL_MACHINE);
                    }
                }
                RegCloseKey(hEntry);
            }
            RegCloseKey(hAp);
        }

        // MuiCache
        const wchar_t* muiSub = L"Software\\Classes\\Local Settings\\Software\\Microsoft\\Windows\\Shell\\MuiCache";
        HKEY hMui = nullptr;
        if (RegOpenKeyExW(HKEY_CURRENT_USER, muiSub, 0, KEY_READ, &hMui) == ERROR_SUCCESS) {
            DWORD i = 0;
            std::wstring vName(2048, L'\0');
            while (true) {
                DWORD nLen = static_cast<DWORD>(vName.size());
                if (RegEnumValueW(hMui, i++, vName.data(), &nLen, nullptr, nullptr, nullptr, nullptr) != ERROR_SUCCESS) break;
                const std::wstring valNameW(vName.data(), nLen);
                if (startsWithPathPrefix(normalizeCmp(valNameW), installLocNorm)) {
                    addRegLeftover(std::wstring(L"HKCU\\") + muiSub,
                                   "reg_value", "mui_cache", WinUtils::wstringToUtf8(valNameW),
                                   "64", "high", "exact_path_ref", false);
                }
            }
            RegCloseKey(hMui);
        }

        // Services referencing InstallLocation (unchecked by default for safety!)
        const wchar_t* svcBase = L"SYSTEM\\CurrentControlSet\\Services";
        HKEY hSvcRoot = nullptr;
        if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, svcBase, 0, KEY_READ, &hSvcRoot) == ERROR_SUCCESS) {
            DWORD i = 0;
            std::wstring svcBuf(256, L'\0');
            while (true) {
                DWORD sLen = static_cast<DWORD>(svcBuf.size());
                if (RegEnumKeyExW(hSvcRoot, i++, svcBuf.data(), &sLen, nullptr, nullptr, nullptr, nullptr) != ERROR_SUCCESS) break;
                const std::wstring svcName(svcBuf.data(), sLen);
                HKEY hSvc = nullptr;
                if (RegOpenKeyExW(hSvcRoot, svcName.c_str(), 0, KEY_READ, &hSvc) != ERROR_SUCCESS) continue;
                wchar_t imgBuf[2048]{};
                DWORD bytes = sizeof(imgBuf);
                DWORD type = 0;
                if (RegQueryValueExW(hSvc, L"ImagePath", nullptr, &type, reinterpret_cast<LPBYTE>(imgBuf), &bytes) == ERROR_SUCCESS &&
                    (type == REG_SZ || type == REG_EXPAND_SZ)) {
                    if (startsWithPathPrefix(normalizeCmp(expandEnvW(imgBuf)), installLocNorm)) {
                        addRegLeftover(std::wstring(L"HKLM\\") + svcBase + L"\\" + svcName,
                                       "service", "service", WinUtils::wstringToUtf8(svcName),
                                       "64", "medium", "service_path_ref", true);
                    }
                }
                RegCloseKey(hSvc);
            }
            RegCloseKey(hSvcRoot);
        }

        // Software\Classes (file associations / URL protocols / shell verbs referencing InstallLocation)
        const std::pair<HKEY, const wchar_t*> classRoots[] = {
            {HKEY_CURRENT_USER, L"HKCU"},
            {HKEY_LOCAL_MACHINE, L"HKLM"},
        };
        for (const auto& [hRoot, hiveLabel] : classRoots) {
            HKEY hClasses = nullptr;
            if (RegOpenKeyExW(hRoot, L"Software\\Classes", 0, KEY_READ, &hClasses) != ERROR_SUCCESS) continue;
            DWORD idx = 0;
            int scannedKeys = 0;
            std::wstring clsBuf(256, L'\0');
            while (scannedKeys++ < 2500) {
                DWORD cLen = static_cast<DWORD>(clsBuf.size());
                if (RegEnumKeyExW(hClasses, idx++, clsBuf.data(), &cLen, nullptr, nullptr, nullptr, nullptr) != ERROR_SUCCESS) break;
                const std::wstring clsName(clsBuf.data(), cLen);
                if (clsName.empty() || clsName.front() == L'.') continue;
                bool matched = false;
                for (const wchar_t* probe : {L"\\shell\\open\\command", L"\\DefaultIcon", L"\\CLSID", L"\\LocalServer32"}) {
                    const std::wstring probeSub = clsName + probe;
                    HKEY hProbe = nullptr;
                    if (RegOpenKeyExW(hClasses, probeSub.c_str(), 0, KEY_READ, &hProbe) != ERROR_SUCCESS) continue;
                    wchar_t valBuf[2048]{};
                    DWORD bytes = sizeof(valBuf);
                    DWORD type = 0;
                    if (RegQueryValueExW(hProbe, nullptr, nullptr, &type, reinterpret_cast<LPBYTE>(valBuf), &bytes) == ERROR_SUCCESS &&
                        (type == REG_SZ || type == REG_EXPAND_SZ)) {
                        if (startsWithPathPrefix(normalizeCmp(expandEnvW(valBuf)), installLocNorm)) {
                            matched = true;
                        }
                    }
                    RegCloseKey(hProbe);
                    if (matched) break;
                }
                if (matched) {
                    const std::wstring full = std::wstring(hiveLabel) + L"\\Software\\Classes\\" + clsName;
                    addRegLeftover(full, "reg_key", "classes", "", "64",
                                   "high", "exact_path_ref", hRoot == HKEY_LOCAL_MACHINE);
                }
            }
            RegCloseKey(hClasses);
        }

        // Windows Firewall rules referencing InstallLocation
        const wchar_t* fwSub = L"SYSTEM\\CurrentControlSet\\Services\\SharedAccess\\Parameters\\FirewallPolicy\\FirewallRules";
        HKEY hFw = nullptr;
        if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, fwSub, 0, KEY_READ, &hFw) == ERROR_SUCCESS) {
            DWORD idx = 0;
            std::wstring vName(512, L'\0');
            std::vector<BYTE> data(8192);
            while (idx < 3000) {
                DWORD nLen = static_cast<DWORD>(vName.size());
                DWORD dLen = static_cast<DWORD>(data.size());
                DWORD type = 0;
                const LONG rc = RegEnumValueW(hFw, idx++, vName.data(), &nLen, nullptr, &type, data.data(), &dLen);
                if (rc == ERROR_NO_MORE_ITEMS) break;
                if (rc != ERROR_SUCCESS || type != REG_SZ) continue;
                std::wstring ruleW(reinterpret_cast<const wchar_t*>(data.data()), dLen / sizeof(wchar_t));
                while (!ruleW.empty() && ruleW.back() == L'\0') ruleW.pop_back();
                const std::wstring ruleLow = toLowerW(ruleW);
                const size_t appPos = ruleLow.find(L"|app=");
                if (appPos != std::wstring::npos) {
                    const size_t valStart = appPos + 5;
                    const size_t valEnd = ruleLow.find(L'|', valStart);
                    const std::wstring appPath = expandEnvW(ruleW.substr(valStart, valEnd == std::wstring::npos ? valEnd : valEnd - valStart));
                    if (startsWithPathPrefix(normalizeCmp(appPath), installLocNorm)) {
                        addRegLeftover(std::wstring(L"HKLM\\") + fwSub, "reg_value", "firewall",
                                       WinUtils::wstringToUtf8(std::wstring(vName.data(), nLen)),
                                       "64", "high", "exact_path_ref", true);
                    }
                }
            }
            RegCloseKey(hFw);
        }

        // Scheduled Tasks via ITaskService (read-only COM scan; unchecked by default for safety)
        {
            Microsoft::WRL::ComPtr<ITaskService> taskSvc;
            if (SUCCEEDED(CoCreateInstance(CLSID_TaskScheduler, nullptr, CLSCTX_INPROC_SERVER,
                                           IID_PPV_ARGS(&taskSvc))) && taskSvc) {
                VARIANT emptyVar{};
                VariantInit(&emptyVar);
                if (SUCCEEDED(taskSvc->Connect(emptyVar, emptyVar, emptyVar, emptyVar))) {
                    int taskBudget = 500;
                    auto walkFolder = [&](auto&& self, ITaskFolder* folder, int depth) -> void {
                        if (!folder || depth > 5 || taskBudget <= 0) return;
                        Microsoft::WRL::ComPtr<IRegisteredTaskCollection> tasks;
                        if (SUCCEEDED(folder->GetTasks(TASK_ENUM_HIDDEN, &tasks)) && tasks) {
                            LONG tCount = 0;
                            tasks->get_Count(&tCount);
                            for (LONG ti = 1; ti <= tCount && taskBudget > 0; ++ti) {
                                --taskBudget;
                                VARIANT idxVar{};
                                idxVar.vt = VT_I4;
                                idxVar.lVal = ti;
                                Microsoft::WRL::ComPtr<IRegisteredTask> task;
                                if (FAILED(tasks->get_Item(idxVar, &task)) || !task) continue;
                                Microsoft::WRL::ComPtr<ITaskDefinition> def;
                                if (FAILED(task->get_Definition(&def)) || !def) continue;
                                Microsoft::WRL::ComPtr<IActionCollection> actions;
                                if (FAILED(def->get_Actions(&actions)) || !actions) continue;
                                LONG aCount = 0;
                                actions->get_Count(&aCount);
                                bool hit = false;
                                for (LONG ai = 1; ai <= aCount && !hit; ++ai) {
                                    Microsoft::WRL::ComPtr<IAction> action;
                                    if (FAILED(actions->get_Item(ai, &action)) || !action) continue;
                                    Microsoft::WRL::ComPtr<IExecAction> execAction;
                                    if (SUCCEEDED(action.As(&execAction)) && execAction) {
                                        BSTR pathBstr = nullptr;
                                        if (SUCCEEDED(execAction->get_Path(&pathBstr)) && pathBstr) {
                                            const std::wstring cmdPath = expandEnvW(std::wstring(pathBstr, SysStringLen(pathBstr)));
                                            SysFreeString(pathBstr);
                                            if (startsWithPathPrefix(normalizeCmp(cmdPath), installLocNorm)) {
                                                hit = true;
                                            }
                                        }
                                    }
                                }
                                if (hit) {
                                    BSTR taskPathBstr = nullptr;
                                    if (SUCCEEDED(task->get_Path(&taskPathBstr)) && taskPathBstr) {
                                        const std::wstring tp(taskPathBstr, SysStringLen(taskPathBstr));
                                        SysFreeString(taskPathBstr);
                                        const std::string tpUtf8 = WinUtils::wstringToUtf8(tp);
                                        if (!seenSpecialIds.insert("task:" + tpUtf8).second) continue;
                                        LeftoverItem item;
                                        item.id = "task:" + tpUtf8;
                                        item.kind = "task";
                                        item.category = "scheduled_task";
                                        item.path = tpUtf8;
                                        item.valueName = tpUtf8;
                                        item.confidence = "medium";
                                        item.reason = "exact_path_ref";
                                        item.defaultSelected = false;
                                        item.requiresAdmin = true;
                                        result.items.push_back(std::move(item));
                                    }
                                }
                            }
                        }
                        Microsoft::WRL::ComPtr<ITaskFolderCollection> subs;
                        if (SUCCEEDED(folder->GetFolders(0, &subs)) && subs) {
                            LONG sCount = 0;
                            subs->get_Count(&sCount);
                            for (LONG si = 1; si <= sCount && taskBudget > 0; ++si) {
                                VARIANT idxVar{};
                                idxVar.vt = VT_I4;
                                idxVar.lVal = si;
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
                        walkFolder(walkFolder, rootFolder.Get(), 0);
                    }
                    if (rootBstr) SysFreeString(rootBstr);
                }
            }
        }
    }

    // 7. MSIX Package Data (unchecked by default since RemovePackageAsync normally removes it)
    if (app.source == "msix" && !app.packageFamilyName.empty()) {
        const std::wstring localDir = getKnownFolderW(FOLDERID_LocalAppData);
        if (!localDir.empty()) {
            const fs::path pkgData = fs::path(localDir) / L"Packages" / WinUtils::utf8ToWstring(app.packageFamilyName);
            addFileLeftover(pkgData, "dir", "appdata_local", "medium", "exact_name_match", false);
        }
    }

    // 8. User Documents / Saved Games / dotfiles (low confidence, unchecked by default to protect saves!)
    const std::wstring docsDir = getKnownFolderW(FOLDERID_Documents);
    const std::wstring savedGamesDir = getKnownFolderW(FOLDERID_SavedGames);
    const std::wstring profileDir = getKnownFolderW(FOLDERID_Profile);
    for (const auto& n : nameVariants) {
        if (isGenericVendorToken(n)) continue;
        if (!docsDir.empty()) {
            addFileLeftover(fs::path(docsDir) / n, "dir", "user_data", "low", "exact_name_match", false);
        }
        if (!savedGamesDir.empty()) {
            addFileLeftover(fs::path(savedGamesDir) / n, "dir", "user_data", "low", "exact_name_match", false);
        }
        if (!profileDir.empty()) {
            addFileLeftover(fs::path(profileDir) / (L"." + n), "dir", "user_data", "low", "exact_name_match", false);
        }
    }

    // Sort: high -> medium -> low, then category, then path
    auto confRank = [](const std::string& c) {
        if (c == "high") return 0;
        if (c == "medium") return 1;
        return 2;
    };
    std::sort(result.items.begin(), result.items.end(), [&](const LeftoverItem& a, const LeftoverItem& b) {
        const int ra = confRank(a.confidence);
        const int rb = confRank(b.confidence);
        if (ra != rb) return ra < rb;
        if (a.category != b.category) return a.category < b.category;
        return a.path < b.path;
    });

    if (comInited) CoUninitialize();
    result.elapsedMs = GetTickCount64() - startTick;
    return result;
}

// ─────────────────────────────────────────────────────────────────────────────
// Safe Cleanup (Defense-in-Depth + Recycle Bin + .reg Backup + FileLocksmith)
// ─────────────────────────────────────────────────────────────────────────────

CleanupResult AppUninstallerEngine::cleanupLeftovers(const std::vector<LeftoverItem>& items,
                                                     bool useRecycleBin,
                                                     bool createRegBackup) {
    const HRESULT comHr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    const bool comInited = SUCCEEDED(comHr);

    CleanupResult result;

    // 1. Pre-export .reg backup for all selected registry entries before modifying anything
    if (createRegBackup) {
        std::vector<LeftoverItem> regItems;
        for (const auto& item : items) {
            if ((item.kind == "reg_key" || item.kind == "reg_value") &&
                (item.kind != "reg_key" || !isProtectedRegistryKey(WinUtils::utf8ToWstring(item.path)))) {
                regItems.push_back(item);
            }
        }
        if (!regItems.empty()) {
            std::string backupPath, backupErr;
            if (writeRegBackupFile(regItems, L"leftover_backup", backupPath, backupErr)) {
                result.backupRegPath = backupPath;
            } else {
                LOG_WARN("AppUninstallerEngine: registry backup failed: {}", backupErr);
            }
        }
    }

    // 2. Execute deletions with strict defense-in-depth validation
    for (const auto& item : items) {
        CleanupItemOutcome outcome;
        outcome.id = item.id;
        outcome.path = item.path;
        outcome.kind = item.kind;

        if (item.kind == "file" || item.kind == "dir" || item.kind == "shortcut") {
            const std::wstring wPath = WinUtils::utf8ToWstring(item.path);
            if (isProtectedPath(wPath)) {
                outcome.status = "skipped";
                outcome.error = "Protected system path refused";
                ++result.skippedCount;
                result.items.push_back(std::move(outcome));
                continue;
            }
            std::string err;
            if (deleteFileWithOptionalRecycle(wPath, useRecycleBin, err)) {
                outcome.status = "deleted";
                outcome.freedBytes = item.sizeBytes;
                result.freedBytes += item.sizeBytes;
                ++result.deletedCount;
                // Remove now-empty parent vendor folder cleanly when safe
                if (item.kind == "dir") {
                    std::error_code pEc;
                    const fs::path parent = fs::path(wPath).parent_path();
                    if (!parent.empty() && !isProtectedPath(parent.wstring()) &&
                        fs::exists(parent, pEc) && fs::is_directory(parent, pEc) && fs::is_empty(parent, pEc)) {
                        const std::wstring pNorm = normalizeCmp(parent.wstring());
                        if (std::count(pNorm.begin(), pNorm.end(), L'\\') >= 3) {
                            fs::remove(parent, pEc);
                        }
                    }
                }
            } else {
                auto locks = probeLocks(wPath);
                if (!locks.empty()) {
                    outcome.status = "locked";
                    outcome.error = err.empty() ? "File or folder is in use" : err;
                    outcome.lockedBy = std::move(locks);
                    ++result.lockedCount;
                } else {
                    outcome.status = "failed";
                    outcome.error = err;
                    ++result.failedCount;
                }
            }
        } else if (item.kind == "reg_key") {
            const std::wstring fullW = WinUtils::utf8ToWstring(item.path);
            if (isProtectedRegistryKey(fullW)) {
                outcome.status = "skipped";
                outcome.error = "Protected registry key refused";
                ++result.skippedCount;
                result.items.push_back(std::move(outcome));
                continue;
            }
            void* rawRoot = nullptr;
            std::wstring hiveName, subKey;
            if (!parseFullRegistryPath(fullW, rawRoot, hiveName, subKey)) {
                outcome.status = "failed";
                outcome.error = "Invalid registry key path";
                ++result.failedCount;
            } else {
                HKEY hRoot = static_cast<HKEY>(rawRoot);
                REGSAM view = (item.registryView == "32") ? KEY_WOW64_32KEY : KEY_WOW64_64KEY;
                HKEY hParent = nullptr;
                const LONG openRc = RegOpenKeyExW(hRoot, subKey.c_str(), 0, DELETE | KEY_ENUMERATE_SUB_KEYS | KEY_QUERY_VALUE | view, &hParent);
                if (openRc == ERROR_FILE_NOT_FOUND) {
                    outcome.status = "deleted";
                    ++result.deletedCount;
                } else if (openRc != ERROR_SUCCESS) {
                    outcome.status = "failed";
                    outcome.error = "Cannot open key for deletion (error " + std::to_string(openRc) + ")";
                    ++result.failedCount;
                } else {
                    RegDeleteTreeW(hParent, nullptr);
                    RegCloseKey(hParent);
                    const LONG delRc = RegDeleteKeyExW(hRoot, subKey.c_str(), view, 0);
                    if (delRc == ERROR_SUCCESS || delRc == ERROR_FILE_NOT_FOUND) {
                        outcome.status = "deleted";
                        ++result.deletedCount;
                    } else {
                        outcome.status = "failed";
                        outcome.error = "RegDeleteKeyExW failed (error " + std::to_string(delRc) + ")";
                        ++result.failedCount;
                    }
                }
            }
        } else if (item.kind == "reg_value") {
            const std::wstring fullW = WinUtils::utf8ToWstring(item.path);
            const std::wstring valW = WinUtils::utf8ToWstring(item.valueName);
            const std::wstring valLow = toLowerW(valW);
            if (item.valueName.empty() ||
                valLow.find(L"fuyukit") != std::wstring::npos ||
                valLow.find(L"tools3000") != std::wstring::npos) {
                outcome.status = "skipped";
                outcome.error = "Protected or empty registry value name refused";
                ++result.skippedCount;
                result.items.push_back(std::move(outcome));
                continue;
            }
            void* rawRoot = nullptr;
            std::wstring hiveName, subKey;
            if (!parseFullRegistryPath(fullW, rawRoot, hiveName, subKey)) {
                outcome.status = "failed";
                outcome.error = "Invalid registry key path";
                ++result.failedCount;
            } else {
                HKEY hRoot = static_cast<HKEY>(rawRoot);
                REGSAM view = (item.registryView == "32") ? KEY_WOW64_32KEY : KEY_WOW64_64KEY;
                HKEY hKey = nullptr;
                const LONG openRc = RegOpenKeyExW(hRoot, subKey.c_str(), 0, KEY_SET_VALUE | view, &hKey);
                if (openRc == ERROR_FILE_NOT_FOUND) {
                    outcome.status = "deleted";
                    ++result.deletedCount;
                } else if (openRc != ERROR_SUCCESS) {
                    outcome.status = "failed";
                    outcome.error = "Cannot open key to delete value (error " + std::to_string(openRc) + ")";
                    ++result.failedCount;
                } else {
                    const LONG delRc = RegDeleteValueW(hKey, WinUtils::utf8ToWstring(item.valueName).c_str());
                    RegCloseKey(hKey);
                    if (delRc == ERROR_SUCCESS || delRc == ERROR_FILE_NOT_FOUND) {
                        outcome.status = "deleted";
                        ++result.deletedCount;
                    } else {
                        outcome.status = "failed";
                        outcome.error = "RegDeleteValueW failed (error " + std::to_string(delRc) + ")";
                        ++result.failedCount;
                    }
                }
            }
        } else if (item.kind == "service") {
            std::string err;
            if (deleteWindowsService(item.valueName, err)) {
                outcome.status = "deleted";
                ++result.deletedCount;
            } else {
                outcome.status = "failed";
                outcome.error = err;
                ++result.failedCount;
            }
        } else if (item.kind == "task") {
            std::wstring fullTask = WinUtils::utf8ToWstring(item.valueName.empty() ? item.path : item.valueName);
            const size_t lastSlash = fullTask.find_last_of(L'\\');
            if (lastSlash == std::wstring::npos || lastSlash + 1 >= fullTask.size()) {
                outcome.status = "failed";
                outcome.error = "Invalid scheduled task path";
                ++result.failedCount;
            } else {
                const std::wstring folderStr = (lastSlash == 0) ? L"\\" : fullTask.substr(0, lastSlash);
                const std::wstring taskName = fullTask.substr(lastSlash + 1);
                Microsoft::WRL::ComPtr<ITaskService> taskSvc;
                HRESULT hr = CoCreateInstance(CLSID_TaskScheduler, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&taskSvc));
                VARIANT emptyVar{};
                VariantInit(&emptyVar);
                if (SUCCEEDED(hr) && taskSvc && SUCCEEDED(hr = taskSvc->Connect(emptyVar, emptyVar, emptyVar, emptyVar))) {
                    Microsoft::WRL::ComPtr<ITaskFolder> folder;
                    BSTR fBstr = SysAllocString(folderStr.c_str());
                    BSTR nBstr = SysAllocString(taskName.c_str());
                    if (fBstr && nBstr && SUCCEEDED(hr = taskSvc->GetFolder(fBstr, &folder)) && folder) {
                        hr = folder->DeleteTask(nBstr, 0);
                    }
                    if (fBstr) SysFreeString(fBstr);
                    if (nBstr) SysFreeString(nBstr);
                }
                if (SUCCEEDED(hr)) {
                    outcome.status = "deleted";
                    ++result.deletedCount;
                } else {
                    outcome.status = "failed";
                    outcome.error = "DeleteTask failed (hr=" + std::to_string(hr) + ")";
                    ++result.failedCount;
                }
            }
        } else {
            outcome.status = "skipped";
            outcome.error = "Unknown leftover item kind";
            ++result.skippedCount;
        }
        result.items.push_back(std::move(outcome));
    }

    if (comInited) CoUninitialize();
    return result;
}

}  // namespace tools3000::core
