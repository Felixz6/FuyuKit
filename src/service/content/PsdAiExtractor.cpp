#include "PsdAiExtractor.h"
#include "ContentMatchUtils.h"
#include "ContentTextCache.h"
#include "../SafeMappedRead.h"
#include "parsers_rs/FuyuKitParsersFfi.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <algorithm>
#include <climits>
#include <string>
#include <string_view>
#include <vector>

namespace tools3000::service::content {

namespace {

constexpr uint64_t MaxPsdAiFileBytes = 100ULL * 1024ULL * 1024ULL;

uint8_t checkCancelThunk(const void* ctx) noexcept {
    const auto* cb = static_cast<const CancellationCheck*>(ctx);
    return (cb && *cb && (*cb)()) ? 1u : 0u;
}

std::wstring utf8ToWide(std::string_view utf8) {
    if (utf8.empty()) return {};
    const int capped = static_cast<int>((std::min<size_t>)(utf8.size(), static_cast<size_t>(INT_MAX)));
    const int wideLen = MultiByteToWideChar(CP_UTF8, 0, utf8.data(), capped, nullptr, 0);
    if (wideLen <= 0) return {};
    std::wstring result(static_cast<size_t>(wideLen), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, utf8.data(), capped, result.data(), wideLen);
    return result;
}

} // namespace

PsdAiExtractor::PsdAiExtractor() {
    m_supportedExts.insert(L"psd");
    m_supportedExts.insert(L"psb");
}

bool PsdAiExtractor::canHandle(std::wstring_view extension) const {
    const std::wstring lowerExt = ContentFormatFilter::normalizeExt(extension);
    if (lowerExt.empty()) return false;
    return m_supportedExts.find(lowerExt) != m_supportedExts.end();
}

bool PsdAiExtractor::extractPsdAiText(
    const uint8_t* pData,
    size_t dataSize,
    std::wstring& outExtractedText,
    const CancellationCheck& isCancelled
) const {
    outExtractedText.clear();
    if (!pData || dataSize < 12 || (isCancelled && isCancelled())) {
        return false;
    }
    char* utf8Ptr = fkp_psd_ai_extract_text(
        pData,
        dataSize,
        isCancelled ? &checkCancelThunk : nullptr,
        isCancelled ? &isCancelled : nullptr);
    if (!utf8Ptr) {
        return false;
    }
    outExtractedText = utf8ToWide(utf8Ptr);
    fkp_free_string(utf8Ptr);
    return !outExtractedText.empty();
}

bool PsdAiExtractor::searchContent(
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

bool PsdAiExtractor::searchContentTerms(
    const std::wstring& filePath,
    const std::vector<std::wstring>& queryTerms,
    bool caseSensitive,
    std::vector<ContentSnippet>& outSnippets,
    size_t maxSnippetsPerFile,
    const CancellationCheck& isCancelled
) {
    if (queryTerms.empty() || (isCancelled && isCancelled())) return false;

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
    if (stamp.fileSize == 0 || stamp.fileSize > MaxPsdAiFileBytes) {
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
        if (!hMapping) {
            return false;
        }
        HandleCloser mapCloser{hMapping};

        const auto* pData = static_cast<const uint8_t*>(
            MapViewOfFile(hMapping, FILE_MAP_READ, 0, 0, mapSize));
        if (!pData) {
            return false;
        }
        struct ViewGuard {
            const void* ptr;
            ~ViewGuard() {
                if (ptr) UnmapViewOfFile(ptr);
            }
        } viewGuard{pData};

        std::vector<uint8_t> residentBytes;
        bool inPageError = false;
        if (!copyMappedViewSafe(pData, mapSize, residentBytes, inPageError, isCancelled) || inPageError) {
            return false;
        }

        if (!extractPsdAiText(residentBytes.data(), residentBytes.size(), extractedAllText, isCancelled)) {
            extractedAllText.clear();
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
