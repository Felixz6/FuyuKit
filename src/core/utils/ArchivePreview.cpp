#include "core/utils/ArchivePreview.h"
#include "core/utils/WinUtils.h"
#include "parsers_rs/FuyuKitParsersFfi.h"

#include <windows.h>

#include <algorithm>
#include <cstdint>
#include <filesystem>
#include <nlohmann/json.hpp>
#include <string>
#include <vector>

namespace tools3000::core {

namespace {

constexpr size_t kMaxCentralDirBytes = 16u * 1024u * 1024u;
constexpr uint64_t kMaxInMemoryArchiveBytes = 64ull * 1024ull * 1024ull;

struct ScopedWinHandle {
    HANDLE h = INVALID_HANDLE_VALUE;
    ~ScopedWinHandle() {
        if (h != INVALID_HANDLE_VALUE && h != nullptr) {
            CloseHandle(h);
        }
    }
};

bool readFileAt(HANDLE h, uint64_t offset, void* dst, size_t bytes, size_t& outRead) noexcept {
    outRead = 0;
    LARGE_INTEGER pos{};
    pos.QuadPart = static_cast<LONGLONG>(offset);
    if (!SetFilePointerEx(h, pos, nullptr, FILE_BEGIN)) return false;

    uint8_t* ptr = static_cast<uint8_t*>(dst);
    size_t remaining = bytes;
    while (remaining > 0) {
        const DWORD chunk = static_cast<DWORD>((std::min)(remaining, static_cast<size_t>(1u << 20)));
        DWORD got = 0;
        if (!ReadFile(h, ptr, chunk, &got, nullptr)) return false;
        if (got == 0) break;
        ptr += got;
        outRead += got;
        remaining -= got;
    }
    return true;
}

std::string normalizeArchiveEntryPath(std::string raw) {
    for (char& ch : raw) {
        if (ch == '\\') ch = '/';
    }
    while (raw.size() >= 2 && raw[0] == '.' && raw[1] == '/') {
        raw.erase(0, 2);
    }
    while (!raw.empty() && raw.front() == '/') {
        raw.erase(0, 1);
    }
    return raw;
}

int hexVal(char ch) noexcept {
    if (ch >= '0' && ch <= '9') return ch - '0';
    if (ch >= 'a' && ch <= 'f') return ch - 'a' + 10;
    if (ch >= 'A' && ch <= 'F') return ch - 'A' + 10;
    return -1;
}

std::string decodeHexWithAcp(const std::string& hex, const std::string& fallbackUtf8) {
    if (hex.empty() || (hex.size() % 2) != 0) return fallbackUtf8;
    std::string raw;
    raw.reserve(hex.size() / 2);
    for (size_t i = 0; i < hex.size(); i += 2) {
        const int hi = hexVal(hex[i]);
        const int lo = hexVal(hex[i + 1]);
        if (hi < 0 || lo < 0) return fallbackUtf8;
        raw.push_back(static_cast<char>((hi << 4) | lo));
    }
    const int acpChars = MultiByteToWideChar(
        CP_ACP, 0, raw.data(), static_cast<int>(raw.size()), nullptr, 0);
    if (acpChars <= 0) return fallbackUtf8;
    std::wstring wide(static_cast<size_t>(acpChars), L'\0');
    MultiByteToWideChar(CP_ACP, 0, raw.data(), static_cast<int>(raw.size()), wide.data(), acpChars);
    return normalizeArchiveEntryPath(WinUtils::wstringToUtf8(wide));
}

bool populateArchiveResultFromJson(const char* jsonStr, ArchivePreviewResult& out, bool preserveFormat) {
    if (!jsonStr) return false;
    nlohmann::json j = nlohmann::json::parse(jsonStr, nullptr, false);
    if (j.is_discarded() || !j.is_object() || !j.value("ok", false)) {
        return false;
    }
    out.ok = true;
    if (!preserveFormat) {
        const std::string fmt = j.value("format", std::string{});
        if (!fmt.empty()) out.format = fmt;
    }
    out.encrypted = j.value("encrypted", false);
    out.truncated = j.value("truncated", false);
    out.totalEntries = j.value("totalEntries", uint64_t{0});
    out.totalFiles = j.value("totalFiles", uint64_t{0});
    out.totalFolders = j.value("totalFolders", uint64_t{0});
    out.totalUncompressedBytes = j.value("totalUncompressedBytes", uint64_t{0});
    out.entries.clear();
    if (auto it = j.find("entries"); it != j.end() && it->is_array()) {
        out.entries.reserve(it->size());
        for (const auto& item : *it) {
            if (!item.is_object()) continue;
            ArchiveEntryInfo info;
            std::string path = item.value("path", std::string{});
            if (auto hx = item.find("rawNameHex"); hx != item.end() && hx->is_string()) {
                path = decodeHexWithAcp(hx->get<std::string>(), path);
            }
            info.path = std::move(path);
            info.isDirectory = item.value("isDirectory", false);
            info.uncompressedSize = item.value("uncompressedSize", uint64_t{0});
            info.compressedSize = item.value("compressedSize", uint64_t{0});
            info.encrypted = item.value("encrypted", false);
            info.modified = item.value("modified", std::string{});
            out.entries.push_back(std::move(info));
        }
    }
    return true;
}

bool inspectZipHandle(HANDLE hFile, uint64_t fileSize, size_t maxDisplayEntries, ArchivePreviewResult& out) {
    if (fileSize < 22) return false;

    const size_t tailLen = static_cast<size_t>((std::min)(fileSize, static_cast<uint64_t>(65557u + 64u)));
    const uint64_t tailOffset = fileSize - tailLen;
    std::vector<uint8_t> tail(tailLen);
    size_t got = 0;
    if (!readFileAt(hFile, tailOffset, tail.data(), tailLen, got) || got < 22) {
        return false;
    }

    FkpZipEocdInfo eocd{};
    if (!fkp_zip_find_eocd(tail.data(), got, fileSize, &eocd)) {
        return false;
    }
    if (eocd.has_zip64_locator && eocd.zip64_eocd_offset + 56 <= fileSize) {
        uint8_t z64[56]{};
        size_t z64Read = 0;
        if (readFileAt(hFile, eocd.zip64_eocd_offset, z64, sizeof(z64), z64Read) && z64Read == sizeof(z64)) {
            uint64_t t = 0, s = 0, o = 0;
            if (fkp_zip_parse_zip64_eocd(z64, sizeof(z64), &t, &s, &o)) {
                eocd.total_entries = t;
                eocd.cd_size = s;
                eocd.cd_offset = o;
            }
        }
    }

    if (eocd.cd_offset >= fileSize || eocd.cd_size == 0) {
        out.ok = true;
        out.totalEntries = 0;
        return true;
    }

    const size_t bytesToRead = static_cast<size_t>((std::min)(
        (std::min)(eocd.cd_size, fileSize - eocd.cd_offset),
        static_cast<uint64_t>(kMaxCentralDirBytes)));
    std::vector<uint8_t> cd(bytesToRead);
    size_t cdRead = 0;
    if (!readFileAt(hFile, eocd.cd_offset, cd.data(), bytesToRead, cdRead) || cdRead < 46) {
        return false;
    }

    char* jsonStr = fkp_zip_inspect_cd_json(
        cd.data(), cdRead, eocd.total_entries, eocd.cd_size > bytesToRead ? 1 : 0, maxDisplayEntries);
    const bool ok = populateArchiveResultFromJson(jsonStr, out, true);
    fkp_free_string(jsonStr);
    return ok;
}

bool readWholeBounded(HANDLE hFile, uint64_t fileSize, std::vector<uint8_t>& out) {
    out.clear();
    if (fileSize == 0 || fileSize > kMaxInMemoryArchiveBytes) return false;
    out.resize(static_cast<size_t>(fileSize));
    size_t got = 0;
    if (!readFileAt(hFile, 0, out.data(), out.size(), got) || got == 0) {
        out.clear();
        return false;
    }
    out.resize(got);
    return true;
}

bool tryInspectViaWindowsSystemTar(const std::wstring& filePath,
                                   size_t maxDisplayEntries,
                                   ArchivePreviewResult& out) {
    wchar_t sysDir[MAX_PATH]{};
    const UINT sysLen = GetSystemDirectoryW(sysDir, MAX_PATH);
    if (sysLen == 0 || sysLen >= MAX_PATH) return false;

    const std::filesystem::path tarExe = std::filesystem::path(sysDir) / L"tar.exe";
    std::error_code ec;
    if (!std::filesystem::is_regular_file(tarExe, ec)) return false;

    SECURITY_ATTRIBUTES sa{};
    sa.nLength = sizeof(sa);
    sa.bInheritHandle = TRUE;

    HANDLE readPipe = nullptr;
    HANDLE writePipe = nullptr;
    if (!CreatePipe(&readPipe, &writePipe, &sa, 0)) return false;
    SetHandleInformation(readPipe, HANDLE_FLAG_INHERIT, 0);

    STARTUPINFOEXW siEx{};
    siEx.StartupInfo.cb = sizeof(siEx.StartupInfo);
    siEx.StartupInfo.dwFlags = STARTF_USESTDHANDLES | STARTF_USESHOWWINDOW;
    siEx.StartupInfo.wShowWindow = SW_HIDE;
    siEx.StartupInfo.hStdOutput = writePipe;
    siEx.StartupInfo.hStdError = writePipe;
    siEx.StartupInfo.hStdInput = nullptr;

    SIZE_T attrListSize = 0;
    InitializeProcThreadAttributeList(nullptr, 1, 0, &attrListSize);
    std::vector<BYTE> attrListBuf(attrListSize);
    bool hasHandleList = false;
    HANDLE inheritedHandles[1] = {writePipe};
    if (attrListSize > 0) {
        auto* attrList = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(attrListBuf.data());
        if (InitializeProcThreadAttributeList(attrList, 1, 0, &attrListSize)) {
            if (UpdateProcThreadAttribute(
                    attrList, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST,
                    inheritedHandles, sizeof(inheritedHandles), nullptr, nullptr)) {
                siEx.StartupInfo.cb = sizeof(siEx);
                siEx.lpAttributeList = attrList;
                hasHandleList = true;
            } else {
                DeleteProcThreadAttributeList(attrList);
            }
        }
    }

    PROCESS_INFORMATION pi{};
    std::wstring cmdLine = L"\"" + tarExe.wstring() + L"\" -tf \"" + filePath + L"\"";
    DWORD createFlags = CREATE_NO_WINDOW | BELOW_NORMAL_PRIORITY_CLASS;
    if (hasHandleList) {
        createFlags |= EXTENDED_STARTUPINFO_PRESENT;
    }
    const BOOL ok = CreateProcessW(
        tarExe.wstring().c_str(),
        cmdLine.data(),
        nullptr,
        nullptr,
        TRUE,
        createFlags,
        nullptr,
        nullptr,
        hasHandleList ? reinterpret_cast<LPSTARTUPINFOW>(&siEx) : &siEx.StartupInfo,
        &pi);
    if (hasHandleList) {
        DeleteProcThreadAttributeList(siEx.lpAttributeList);
    }
    CloseHandle(writePipe);
    if (!ok) {
        CloseHandle(readPipe);
        return false;
    }

    std::string output;
    output.reserve(32 * 1024);
    const ULONGLONG deadline = GetTickCount64() + 1800;
    char buf[4096];
    while (GetTickCount64() < deadline) {
        DWORD avail = 0;
        if (!PeekNamedPipe(readPipe, nullptr, 0, nullptr, &avail, nullptr)) break;
        if (avail > 0) {
            DWORD got = 0;
            if (ReadFile(readPipe, buf, sizeof(buf), &got, nullptr) && got > 0) {
                if (output.size() < 2u * 1024u * 1024u) {
                    output.append(buf, got);
                } else {
                    out.truncated = true;
                }
            }
            continue;
        }
        if (WaitForSingleObject(pi.hProcess, 15) == WAIT_OBJECT_0) {
            while (PeekNamedPipe(readPipe, nullptr, 0, nullptr, &avail, nullptr) && avail > 0) {
                DWORD got = 0;
                if (!ReadFile(readPipe, buf, sizeof(buf), &got, nullptr) || got == 0) break;
                if (output.size() < 2u * 1024u * 1024u) {
                    output.append(buf, got);
                }
            }
            break;
        }
    }

    DWORD exitCode = 1;
    if (WaitForSingleObject(pi.hProcess, 0) != WAIT_OBJECT_0) {
        TerminateProcess(pi.hProcess, 1);
    } else {
        GetExitCodeProcess(pi.hProcess, &exitCode);
    }
    CloseHandle(readPipe);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);

    if (exitCode != 0 || output.empty()) {
        const std::string lowerOut = WinUtils::toLower(output);
        if (lowerOut.find("passphrase") != std::string::npos ||
            lowerOut.find("encrypted") != std::string::npos ||
            lowerOut.find("password") != std::string::npos) {
            out.encrypted = true;
        }
        return false;
    }

    size_t start = 0;
    while (start < output.size()) {
        size_t end = output.find('\n', start);
        if (end == std::string::npos) end = output.size();
        std::string line = output.substr(start, end - start);
        if (!line.empty() && line.back() == '\r') line.pop_back();
        start = end + 1;

        if (line.empty()) continue;
        if (line.rfind("tar:", 0) == 0 || line.rfind("tar.exe:", 0) == 0) continue;

        const bool isDir = line.back() == '/' || line.back() == '\\';
        std::string clean = normalizeArchiveEntryPath(std::move(line));
        while (!clean.empty() && clean.back() == '/') clean.pop_back();
        if (clean.empty()) continue;

        ++out.totalEntries;
        if (isDir) ++out.totalFolders;
        else ++out.totalFiles;

        if (out.entries.size() < maxDisplayEntries) {
            ArchiveEntryInfo info;
            info.path = std::move(clean);
            info.isDirectory = isDir;
            out.entries.push_back(std::move(info));
        } else {
            out.truncated = true;
        }
    }

    if (out.totalEntries > 0) {
        out.ok = true;
        out.detailNote = "Windows libarchive";
        return true;
    }
    return false;
}

}  // namespace

ArchivePreviewResult ArchivePreview::inspectArchive(const std::wstring& filePath,
                                                    size_t maxDisplayEntries) {
    ArchivePreviewResult result;
    if (filePath.empty()) return result;

    ScopedWinHandle file;
    file.h = CreateFileW(
        filePath.c_str(),
        GENERIC_READ,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
        nullptr,
        OPEN_EXISTING,
        FILE_ATTRIBUTE_NORMAL | FILE_FLAG_RANDOM_ACCESS,
        nullptr);
    if (file.h == INVALID_HANDLE_VALUE) {
        return result;
    }

    LARGE_INTEGER sz{};
    if (!GetFileSizeEx(file.h, &sz) || sz.QuadPart < 0) {
        return result;
    }
    const uint64_t fileSize = static_cast<uint64_t>(sz.QuadPart);
    result.archiveFileBytes = fileSize;

    const std::wstring lowerPath = WinUtils::toLower(filePath);
    const std::filesystem::path fsPath(filePath);
    const std::wstring extW = WinUtils::toLower(fsPath.extension().wstring());

    uint8_t magic[16]{};
    size_t magicGot = 0;
    readFileAt(file.h, 0, magic, sizeof(magic), magicGot);

    const bool isZipLike =
        extW == L".zip" || extW == L".jar" || extW == L".apk" ||
        extW == L".whl" || extW == L".nupkg" || extW == L".vsix" ||
        extW == L".xpi" || extW == L".epub" ||
        (magicGot >= 4 && magic[0] == 'P' && magic[1] == 'K' && (magic[2] == 3 || magic[2] == 5));

    if (isZipLike) {
        result.format = (extW == L".jar") ? "JAR" :
                        (extW == L".apk") ? "APK" :
                        (extW == L".whl") ? "WHL" :
                        (extW == L".nupkg") ? "NUPKG" : "ZIP";
        if (inspectZipHandle(file.h, fileSize, maxDisplayEntries, result)) {
            return result;
        }
    }

    if (extW == L".tar") {
        result.format = "TAR";
        std::vector<uint8_t> raw;
        if (readWholeBounded(file.h, fileSize, raw)) {
            char* jsonStr = fkp_tar_inspect_json(raw.data(), raw.size(), maxDisplayEntries);
            const bool ok = populateArchiveResultFromJson(jsonStr, result, false);
            fkp_free_string(jsonStr);
            if (ok) return result;
        }
    }

    const bool isTarGz =
        extW == L".tgz" ||
        (lowerPath.size() > 7 && lowerPath.rfind(L".tar.gz") == lowerPath.size() - 7);
    if (isTarGz) {
        result.format = "TAR.GZ";
        std::vector<uint8_t> raw;
        if (readWholeBounded(file.h, fileSize, raw)) {
            char* jsonStr = fkp_targz_inspect_json(raw.data(), raw.size(), maxDisplayEntries);
            const bool ok = populateArchiveResultFromJson(jsonStr, result, false);
            fkp_free_string(jsonStr);
            if (ok) return result;
        }
    }

    if (extW == L".gz") {
        result.format = "GZ";
        std::vector<uint8_t> raw;
        if (readWholeBounded(file.h, fileSize, raw)) {
            char* tarJson = fkp_targz_inspect_json(raw.data(), raw.size(), maxDisplayEntries);
            const bool isTarOk = populateArchiveResultFromJson(tarJson, result, false);
            fkp_free_string(tarJson);
            if (isTarOk) {
                result.format = "TAR.GZ";
                return result;
            }
            const std::string fallback = WinUtils::wstringToUtf8(fsPath.stem().wstring());
            char* gzJson = fkp_gz_inspect_standalone_json(raw.data(), raw.size(), fallback.c_str());
            const bool isGzOk = populateArchiveResultFromJson(gzJson, result, false);
            fkp_free_string(gzJson);
            if (isGzOk) return result;
        }
    }

    if (extW == L".7z" ||
        (magicGot >= 6 && magic[0] == 0x37 && magic[1] == 0x7A && magic[2] == 0xBC &&
         magic[3] == 0xAF && magic[4] == 0x27 && magic[5] == 0x1C)) {
        result.format = "7Z";
        if (magicGot >= 8) {
            result.detailNote = "7z v" + std::to_string(magic[6]) + "." + std::to_string(magic[7]);
        }
    } else if (extW == L".rar" ||
               (magicGot >= 7 && magic[0] == 'R' && magic[1] == 'a' && magic[2] == 'r' &&
                magic[3] == '!' && magic[4] == 0x1A && magic[5] == 0x07)) {
        result.format = (magicGot >= 7 && magic[6] == 0x01) ? "RAR5" : "RAR4";
        result.detailNote = result.format;
    } else if (extW == L".xz" || extW == L".txz") {
        result.format = "TAR.XZ";
    } else if (extW == L".bz2" || extW == L".tbz2") {
        result.format = "TAR.BZ2";
    } else if (extW == L".zst" || extW == L".tzst") {
        result.format = "TAR.ZST";
    } else {
        result.format = "ARCHIVE";
    }

    if (tryInspectViaWindowsSystemTar(filePath, maxDisplayEntries, result)) {
        return result;
    }

    return result;
}

}  // namespace tools3000::core
