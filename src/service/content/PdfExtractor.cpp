#include "PdfExtractor.h"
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
#include <string>
#include <string_view>
#include <vector>

namespace tools3000::service::content {

namespace {

constexpr uint64_t MaxPdfFileBytes = 100ULL * 1024ULL * 1024ULL;

uint8_t checkCancelThunk(const void* ctx) noexcept {
    const auto* cb = static_cast<const CancellationCheck*>(ctx);
    return (cb && *cb && (*cb)()) ? 1u : 0u;
}

size_t fallbackDecodeToUtf8Thunk(
    const void* /*ctx*/,
    const uint8_t* bytesPtr,
    size_t bytesLen,
    uint8_t* outUtf8Ptr,
    size_t outUtf8Cap
) noexcept {
    if (!bytesPtr || bytesLen == 0 || !outUtf8Ptr || outUtf8Cap == 0) {
        return 0;
    }
    const int capped = static_cast<int>((std::min<size_t>)(bytesLen, static_cast<size_t>(INT_MAX)));
    const UINT cp = IsValidCodePage(936) ? 936u : CP_ACP;
    const int wideLen = MultiByteToWideChar(
        cp, 0, reinterpret_cast<const char*>(bytesPtr), capped, nullptr, 0);
    if (wideLen <= 0) {
        return 0;
    }
    std::wstring wide(static_cast<size_t>(wideLen), L'\0');
    MultiByteToWideChar(cp, 0, reinterpret_cast<const char*>(bytesPtr), capped, wide.data(), wideLen);
    const int u8Len = WideCharToMultiByte(
        CP_UTF8, 0, wide.data(), wideLen,
        reinterpret_cast<char*>(outUtf8Ptr),
        static_cast<int>((std::min<size_t>)(outUtf8Cap, static_cast<size_t>(INT_MAX))),
        nullptr, nullptr);
    return (u8Len > 0) ? static_cast<size_t>(u8Len) : 0;
}

std::wstring utf8ToWide(std::string_view utf8) {
    if (utf8.empty()) return {};
    const int capped = static_cast<int>((std::min<size_t>)(utf8.size(), static_cast<size_t>(INT_MAX)));
    const int wideLen = MultiByteToWideChar(CP_UTF8, 0, utf8.data(), capped, nullptr, 0);
    if (wideLen <= 0) return {};
    std::wstring out(static_cast<size_t>(wideLen), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, utf8.data(), capped, out.data(), wideLen);
    return out;
}

} // namespace

bool PdfExtractor::canHandle(std::wstring_view extension) const {
    const std::wstring ext = ContentFormatFilter::normalizeExt(extension);
    return ext == L"pdf" || ext == L"ai";
}

bool PdfExtractor::extractPdfTextFromMemory(
    const uint8_t* data,
    size_t size,
    std::wstring& outText,
    const CancellationCheck& isCancelled
) {
    outText.clear();
    if (!data || size < 16 || (isCancelled && isCancelled())) {
        return false;
    }
    char* utf8Ptr = fkp_pdf_extract_text(
        data,
        size,
        isCancelled ? &checkCancelThunk : nullptr,
        isCancelled ? &isCancelled : nullptr,
        &fallbackDecodeToUtf8Thunk,
        nullptr);
    if (!utf8Ptr) {
        return false;
    }
    outText = utf8ToWide(utf8Ptr);
    fkp_free_string(utf8Ptr);
    return !outText.empty();
}

bool PdfExtractor::searchContent(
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

bool PdfExtractor::searchContentTerms(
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
    if (hFile == INVALID_HANDLE_VALUE) {
        return false;
    }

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
    if (stamp.fileSize == 0 || stamp.fileSize > MaxPdfFileBytes) {
        return false;
    }

    std::wstring extractedText;
    bool cacheTruncated = false;
    bool cacheHit = ContentTextCache::instance().tryGetWithTruncation(
        filePath, stamp.fileSize, stamp.lastWriteTime, extractedText, cacheTruncated);
    if (cacheHit && cacheTruncated) {
        if (matchDocumentTextAndBuildSnippets(
                extractedText, queryTerms, caseSensitive, outSnippets, maxSnippetsPerFile, isCancelled)) {
            return true;
        }
        cacheHit = false;
        extractedText.clear();
    }

    if (!cacheHit) {
        const size_t mapSize = static_cast<size_t>(stamp.fileSize);
        HANDLE hMapping = CreateFileMappingW(hFile, nullptr, PAGE_READONLY, 0, 0, nullptr);
        bool extracted = false;
        if (hMapping) {
            HandleCloser mapCloser{hMapping};
            const auto* pData = static_cast<const uint8_t*>(
                MapViewOfFile(hMapping, FILE_MAP_READ, 0, 0, mapSize));
            if (pData) {
                struct ViewGuard {
                    const void* ptr;
                    ~ViewGuard() {
                        if (ptr) UnmapViewOfFile(ptr);
                    }
                } viewGuard{pData};

                std::vector<uint8_t> residentPdfBytes;
                bool inPageError = false;
                if (!copyMappedViewSafe(pData, mapSize, residentPdfBytes, inPageError, isCancelled) || inPageError) {
                    return false;
                }

                extracted = extractPdfTextFromMemory(
                    residentPdfBytes.data(), residentPdfBytes.size(), extractedText, isCancelled);
                if (!extracted) {
                    extractedText.clear();
                }

                bool shouldRunSystemFilterFallback = false;
                const bool fallbackCheckOk = runWithMappedViewGuard([&]() noexcept -> bool {
                    if (extracted && !extractedText.empty()) return false;
                    const std::string_view rawView(
                        reinterpret_cast<const char*>(residentPdfBytes.data()), residentPdfBytes.size());
                    if (rawView.substr(0, (std::min<size_t>)(1024, rawView.size())).find("%PDF-") ==
                        std::string_view::npos) {
                        return true;
                    }
                    return rawView.find("/Encrypt") != std::string_view::npos ||
                           rawView.find("/LZWDecode") != std::string_view::npos ||
                           rawView.find("/ASCII85Decode") != std::string_view::npos ||
                           rawView.find("/ASCIIHexDecode") != std::string_view::npos;
                }, &inPageError);
                if (inPageError) {
                    return false;
                }
                shouldRunSystemFilterFallback = fallbackCheckOk;

                if (!(isCancelled && isCancelled()) && shouldRunSystemFilterFallback) {
                    extracted = WindowsIFilterExtractor::extractViaSystemIFilterFromHandle(
                        hFile,
                        filePath,
                        residentPdfBytes.data(),
                        residentPdfBytes.size(),
                        extractedText,
                        isCancelled
                    );
                }
            } else {
                extracted = WindowsIFilterExtractor::extractViaSystemIFilterFromHandle(
                    hFile, filePath, nullptr, 0, extractedText, isCancelled);
            }
        } else {
            extracted = WindowsIFilterExtractor::extractViaSystemIFilterFromHandle(
                hFile, filePath, nullptr, 0, extractedText, isCancelled);
        }

        if (isCancelled && isCancelled()) {
            return false;
        }

        if (!extracted) {
            extractedText.clear();
        }
        ContentTextCache::instance().put(filePath, stamp.fileSize, stamp.lastWriteTime, extractedText);
    }

    if (extractedText.empty()) {
        return false;
    }

    return matchDocumentTextAndBuildSnippets(
        extractedText,
        queryTerms,
        caseSensitive,
        outSnippets,
        maxSnippetsPerFile,
        isCancelled
    );
}

} // namespace tools3000::service::content
