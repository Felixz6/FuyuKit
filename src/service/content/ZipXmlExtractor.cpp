#include "ZipXmlExtractor.h"
#include "ContentMatchUtils.h"
#include "ContentTextCache.h"
#include "WindowsIFilterExtractor.h"
#include "../SafeMappedRead.h"
#include "parsers_rs/FuyuKitParsersFfi.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <algorithm>
#include <climits>
#include <cstdint>
#include <cstring>
#include <string>
#include <string_view>
#include <vector>

namespace tools3000::service::content {

namespace {

constexpr uint64_t MaxZipDocumentBytes = 100ULL * 1024ULL * 1024ULL;

uint8_t checkCancelThunk(const void* ctx) noexcept {
    const auto* cb = static_cast<const CancellationCheck*>(ctx);
    return (cb && *cb && (*cb)()) ? 1u : 0u;
}

std::string wideToUtf8(std::wstring_view wide) {
    if (wide.empty()) return {};
    const int capped = static_cast<int>((std::min<size_t>)(wide.size(), static_cast<size_t>(INT_MAX)));
    const int len = WideCharToMultiByte(CP_UTF8, 0, wide.data(), capped, nullptr, 0, nullptr, nullptr);
    if (len <= 0) return {};
    std::string out(static_cast<size_t>(len), '\0');
    WideCharToMultiByte(CP_UTF8, 0, wide.data(), capped, out.data(), len, nullptr, nullptr);
    return out;
}

std::wstring utf8ToWide(std::string_view utf8) {
    if (utf8.empty()) return {};
    const int capped = static_cast<int>((std::min<size_t>)(utf8.size(), static_cast<size_t>(INT_MAX)));
    const int len = MultiByteToWideChar(CP_UTF8, 0, utf8.data(), capped, nullptr, 0);
    if (len <= 0) return {};
    std::wstring out(static_cast<size_t>(len), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, utf8.data(), capped, out.data(), len);
    return out;
}

bool hasOle2CompoundHeader(const uint8_t* data, size_t size) noexcept {
    if (!data || size < 8) return false;
    uint8_t header[8]{};
    if (!safeMappedMemcpy(header, data, sizeof(header))) return false;
    static constexpr uint8_t kOle2[8] = {0xD0, 0xCF, 0x11, 0xE0, 0xA1, 0xB1, 0x1A, 0xE1};
    return std::memcmp(header, kOle2, sizeof(kOle2)) == 0;
}

} // namespace

ZipXmlExtractor::ZipXmlExtractor() {
    const wchar_t* exts[] = {
        L"docx", L"dotx", L"docm", L"wps",
        L"xlsx", L"xltx", L"xlsm", L"et",
        L"pptx", L"potx", L"pptm", L"dps",
        L"epub", L"cdr", L"xmind", L"odt", L"ods", L"odp"
    };
    for (const auto* ext : exts) {
        m_supportedExts.insert(ext);
    }
}

bool ZipXmlExtractor::canHandle(std::wstring_view extension) const {
    const std::wstring lowerExt = ContentFormatFilter::normalizeExt(extension);
    if (lowerExt.empty()) return false;
    return m_supportedExts.find(lowerExt) != m_supportedExts.end();
}

bool ZipXmlExtractor::extractZipEntriesText(
    const uint8_t* pZipData,
    size_t zipSize,
    std::wstring_view extension,
    std::wstring& outExtractedText,
    const CancellationCheck& isCancelled
) const {
    outExtractedText.clear();
    if (!pZipData || zipSize < 30 || (isCancelled && isCancelled())) {
        return false;
    }
    const std::wstring lowerExt = ContentFormatFilter::normalizeExt(extension);
    const std::string extUtf8 = wideToUtf8(lowerExt);
    char* utf8Ptr = fkp_zip_xml_extract_text(
        pZipData,
        zipSize,
        extUtf8.c_str(),
        isCancelled ? &checkCancelThunk : nullptr,
        isCancelled ? &isCancelled : nullptr);
    if (!utf8Ptr) {
        return false;
    }
    outExtractedText = utf8ToWide(utf8Ptr);
    fkp_free_string(utf8Ptr);
    return !outExtractedText.empty();
}

bool ZipXmlExtractor::searchContent(
    const std::wstring& filePath,
    std::wstring_view queryPattern,
    bool caseSensitive,
    std::vector<ContentSnippet>& outSnippets,
    size_t maxSnippetsPerFile
) {
    return searchContentTerms(
        filePath,
        splitQueryPatternTerms(queryPattern),
        caseSensitive,
        outSnippets,
        maxSnippetsPerFile,
        {}
    );
}

bool ZipXmlExtractor::searchContentTerms(
    const std::wstring& filePath,
    const std::vector<std::wstring>& queryTerms,
    bool caseSensitive,
    std::vector<ContentSnippet>& outSnippets,
    size_t maxSnippetsPerFile,
    const CancellationCheck& isCancelled
) {
    if (queryTerms.empty() || (isCancelled && isCancelled())) {
        return false;
    }

    HANDLE hFile = CreateFileW(
        filePath.c_str(),
        GENERIC_READ,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
        nullptr,
        OPEN_EXISTING,
        FILE_FLAG_SEQUENTIAL_SCAN | FILE_FLAG_OPEN_REPARSE_POINT,
        nullptr
    );
    if (hFile == INVALID_HANDLE_VALUE) return false;

    struct HandleCloser {
        HANDLE h;
        ~HandleCloser() {
            if (h && h != INVALID_HANDLE_VALUE) CloseHandle(h);
        }
    } fileCloser{hFile};

    BY_HANDLE_FILE_INFORMATION fileInfo{};
    if (GetFileType(hFile) != FILE_TYPE_DISK || !GetFileInformationByHandle(hFile, &fileInfo) ||
        (fileInfo.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)) != 0 ||
        isCloudPlaceholderAttributes(fileInfo.dwFileAttributes)) {
        return false;
    }

    FileCacheStamp stamp{};
    stamp.fileSize = (static_cast<uint64_t>(fileInfo.nFileSizeHigh) << 32) |
                     static_cast<uint64_t>(fileInfo.nFileSizeLow);
    stamp.lastWriteTime = (static_cast<uint64_t>(fileInfo.ftLastWriteTime.dwHighDateTime) << 32) |
                          static_cast<uint64_t>(fileInfo.ftLastWriteTime.dwLowDateTime);
    stamp.valid = true;
    if (stamp.fileSize == 0 || stamp.fileSize > MaxZipDocumentBytes) {
        return false;
    }

    std::wstring extractedAllText;
    bool cacheTruncated = false;
    bool cacheHit = ContentTextCache::instance().tryGetWithTruncation(
        filePath, stamp.fileSize, stamp.lastWriteTime, extractedAllText, cacheTruncated);
    if (cacheHit && cacheTruncated) {
        if (matchDocumentTextAndBuildSnippets(
                extractedAllText, queryTerms, caseSensitive, outSnippets, maxSnippetsPerFile, isCancelled)) {
            return true;
        }
        cacheHit = false;
        extractedAllText.clear();
    }

    if (!cacheHit) {
        const size_t mapSize = static_cast<size_t>(stamp.fileSize);
        HANDLE hMapping = CreateFileMappingW(hFile, nullptr, PAGE_READONLY, 0, 0, nullptr);
        if (!hMapping) return false;
        HandleCloser mapCloser{hMapping};

        const auto* pData = static_cast<const uint8_t*>(
            MapViewOfFile(hMapping, FILE_MAP_READ, 0, 0, mapSize));
        if (!pData) return false;
        struct ViewGuard {
            const void* ptr;
            ~ViewGuard() {
                if (ptr) UnmapViewOfFile(ptr);
            }
        } viewGuard{pData};

        std::wstring ext;
        const size_t dotPos = filePath.rfind(L'.');
        if (dotPos != std::wstring::npos) {
            ext = ContentFormatFilter::normalizeExt(std::wstring_view(filePath).substr(dotPos + 1));
        }

        if (hasOle2CompoundHeader(pData, mapSize)) {
            bool hasText = WindowsIFilterExtractor::extractViaSystemIFilterFromHandle(
                hFile, filePath, pData, mapSize, extractedAllText, isCancelled);
            if (!hasText && !(isCancelled && isCancelled())) {
                WindowsIFilterExtractor::extractViaBinaryTextScan(pData, mapSize, extractedAllText, isCancelled);
            }
        } else {
            // Copy under SEH protection before invoking Rust so EXCEPTION_IN_PAGE_ERROR never faults across FFI.
            std::vector<uint8_t> residentZipBytes;
            bool inPageError = false;
            if (!copyMappedViewSafe(pData, mapSize, residentZipBytes, inPageError, isCancelled) || inPageError) {
                return false;
            }
            if (!extractZipEntriesText(residentZipBytes.data(), residentZipBytes.size(), ext, extractedAllText, isCancelled)) {
                extractedAllText.clear();
            }
        }

        if (isCancelled && isCancelled()) {
            return false;
        }

        ContentTextCache::instance().put(filePath, stamp.fileSize, stamp.lastWriteTime, extractedAllText);
    }

    if (extractedAllText.empty()) {
        return false;
    }

    return matchDocumentTextAndBuildSnippets(
        extractedAllText,
        queryTerms,
        caseSensitive,
        outSnippets,
        maxSnippetsPerFile,
        isCancelled
    );
}

} // namespace tools3000::service::content
