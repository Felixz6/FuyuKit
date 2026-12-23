#include "core/utils/OfficeAndPdfPreview.h"
#include "core/utils/UiThreadJoin.h"
#include "core/utils/WinUtils.h"
#include "parsers_rs/FuyuKitParsersFfi.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <wincrypt.h>
#include <ole2.h>
#include <filter.h>
#include <filterr.h>

#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Data.Pdf.h>
#include <winrt/Windows.Storage.Streams.h>
#include <winrt/Windows.UI.h>

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <cstring>
#include <memory>
#include <mutex>
#include <nlohmann/json.hpp>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace tools3000::core {

namespace {

constexpr uint64_t kMaxPreviewArchiveBytes = 64ULL * 1024ULL * 1024ULL;
constexpr uint8_t kOle2Signature[8] = {0xD0, 0xCF, 0x11, 0xE0, 0xA1, 0xB1, 0x1A, 0xE1};

bool readFileBytesZeroLock(const std::wstring& filePath, uint64_t maxBytes, std::vector<uint8_t>& outBytes) {
    outBytes.clear();
    HANDLE hFile = CreateFileW(
        filePath.c_str(),
        GENERIC_READ,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
        nullptr,
        OPEN_EXISTING,
        FILE_FLAG_SEQUENTIAL_SCAN,
        nullptr);
    if (hFile == INVALID_HANDLE_VALUE) {
        return false;
    }

    LARGE_INTEGER fileSize{};
    if (!GetFileSizeEx(hFile, &fileSize) || fileSize.QuadPart <= 0 ||
        static_cast<uint64_t>(fileSize.QuadPart) > maxBytes) {
        CloseHandle(hFile);
        return false;
    }

    const size_t total = static_cast<size_t>(fileSize.QuadPart);
    outBytes.resize(total);
    size_t offset = 0;
    bool ok = true;
    while (offset < total) {
        const DWORD chunk = static_cast<DWORD>((std::min<size_t>)(total - offset, 1u << 20));
        DWORD readBytes = 0;
        if (!ReadFile(hFile, outBytes.data() + offset, chunk, &readBytes, nullptr) || readBytes == 0) {
            ok = false;
            break;
        }
        offset += readBytes;
    }
    CloseHandle(hFile);
    if (!ok || offset != total) {
        outBytes.clear();
        return false;
    }
    return true;
}

bool containsWideAsciiNeedle(const std::vector<uint8_t>& raw, std::string_view asciiNeedle) noexcept {
    if (asciiNeedle.empty() || raw.size() < asciiNeedle.size() * 2) return false;
    const size_t scanLimit = (std::min<size_t>)(raw.size(), 256 * 1024);
    std::vector<uint8_t> utf16Needle(asciiNeedle.size() * 2, 0);
    for (size_t i = 0; i < asciiNeedle.size(); ++i) {
        utf16Needle[i * 2] = static_cast<uint8_t>(asciiNeedle[i]);
    }
    auto it = std::search(
        raw.begin(),
        raw.begin() + static_cast<std::ptrdiff_t>(scanLimit),
        utf16Needle.begin(),
        utf16Needle.end());
    return it != (raw.begin() + static_cast<std::ptrdiff_t>(scanLimit));
}

bool isEncryptedOle2Container(const std::vector<uint8_t>& raw) noexcept {
    return containsWideAsciiNeedle(raw, "EncryptedPackage") ||
           containsWideAsciiNeedle(raw, "EncryptionInfo") ||
           containsWideAsciiNeedle(raw, "DRMEncryptedTransform");
}

// ── Legacy Office IFilter Safe Extraction (SEH Protected) ─────────────────────
using PfnLoadIFilter = HRESULT (STDAPICALLTYPE*)(PCWSTR pwcsPath, IUnknown* pUnkOuter, void** ppIUnk);

PfnLoadIFilter resolveLoadIFilter() noexcept {
    static std::once_flag s_once;
    static PfnLoadIFilter s_fn = nullptr;
    std::call_once(s_once, []() {
        HMODULE hMod = LoadLibraryExW(L"query.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
        if (!hMod) hMod = LoadLibraryW(L"query.dll");
        if (hMod) {
            s_fn = reinterpret_cast<PfnLoadIFilter>(GetProcAddress(hMod, "LoadIFilter"));
        }
    });
    return s_fn;
}

HRESULT sehCallLoadIFilter(PfnLoadIFilter fn, PCWSTR path, void** ppFilter) noexcept {
    if (!fn || !path || !ppFilter) return E_INVALIDARG;
    *ppFilter = nullptr;
    __try {
        return fn(path, nullptr, ppFilter);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        *ppFilter = nullptr;
        return E_FAIL;
    }
}

HRESULT sehCallIFilterInit(IFilter* pFilter, ULONG grfFlags, ULONG* pdwFlags) noexcept {
    __try {
        return pFilter->Init(grfFlags, 0, nullptr, pdwFlags);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return E_FAIL;
    }
}

HRESULT sehCallIFilterGetChunk(IFilter* pFilter, STAT_CHUNK* pStat) noexcept {
    __try {
        return pFilter->GetChunk(pStat);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return E_FAIL;
    }
}

HRESULT sehCallIFilterGetText(IFilter* pFilter, ULONG* pcwcBuffer, WCHAR* awcBuffer) noexcept {
    __try {
        return pFilter->GetText(pcwcBuffer, awcBuffer);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        *pcwcBuffer = 0;
        return E_FAIL;
    }
}

void sehReleaseUnknown(IUnknown* ptr) noexcept {
    if (!ptr) return;
    __try {
        ptr->Release();
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
}

bool isCurrentThreadStaApartment() noexcept {
    APTTYPE aptType = APTTYPE_CURRENT;
    APTTYPEQUALIFIER aptQualifier = APTTYPEQUALIFIER_NONE;
    if (FAILED(CoGetApartmentType(&aptType, &aptQualifier))) {
        return false;
    }
    return aptType == APTTYPE_STA || aptType == APTTYPE_MAINSTA;
}

std::string encodePngBase64DataUri(const uint8_t* pngData, size_t pngLen) {
    if (!pngData || pngLen == 0) return {};
    DWORD b64Chars = 0;
    if (!CryptBinaryToStringA(
            pngData,
            static_cast<DWORD>(pngLen),
            CRYPT_STRING_BASE64 | CRYPT_STRING_NOCRLF,
            nullptr,
            &b64Chars) || b64Chars == 0) {
        return {};
    }
    static constexpr std::string_view kPrefix = "data:image/png;base64,";
    std::string out;
    out.resize(kPrefix.size() + b64Chars);
    std::memcpy(out.data(), kPrefix.data(), kPrefix.size());
    DWORD written = b64Chars;
    if (!CryptBinaryToStringA(
            pngData,
            static_cast<DWORD>(pngLen),
            CRYPT_STRING_BASE64 | CRYPT_STRING_NOCRLF,
            out.data() + kPrefix.size(),
            &written)) {
        return {};
    }
    out.resize(kPrefix.size() + written);
    while (!out.empty() && out.back() == '\0') {
        out.pop_back();
    }
    return out;
}

bool rawPdfContainsEncryptDictionary(const std::vector<uint8_t>& raw) noexcept {
    static constexpr char kNeedle[] = "/Encrypt";
    if (raw.size() < sizeof(kNeedle) - 1) return false;
    auto it = std::search(
        raw.begin(),
        raw.end(),
        reinterpret_cast<const uint8_t*>(kNeedle),
        reinterpret_cast<const uint8_t*>(kNeedle) + (sizeof(kNeedle) - 1));
    return it != raw.end();
}

PdfPreviewResult rasterizePdfBufferOnMta(
    const std::vector<uint8_t>& rawPdfBytes,
    uint32_t maxPages,
    uint32_t targetWidthPx) {
    PdfPreviewResult res;
    const HRESULT hrCo = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    const bool needUninit = SUCCEEDED(hrCo);

    try {
        winrt::Windows::Storage::Streams::InMemoryRandomAccessStream pdfStream;
        {
            winrt::Windows::Storage::Streams::DataWriter writer(pdfStream);
            writer.WriteBytes(winrt::array_view<const uint8_t>(
                rawPdfBytes.data(), rawPdfBytes.data() + rawPdfBytes.size()));
            writer.StoreAsync().get();
            writer.FlushAsync().get();
            (void)writer.DetachStream();
        }
        pdfStream.Seek(0);

        auto pdfDoc = winrt::Windows::Data::Pdf::PdfDocument::LoadFromStreamAsync(pdfStream).get();
        if (!pdfDoc) {
            if (needUninit) CoUninitialize();
            return res;
        }
        if (pdfDoc.IsPasswordProtected()) {
            res.passwordProtected = true;
            if (needUninit) CoUninitialize();
            return res;
        }

        const uint32_t pageCount = pdfDoc.PageCount();
        res.totalPageCount = pageCount;
        const uint32_t renderCount = (std::min)(pageCount, maxPages);
        res.pageDataUris.reserve(renderCount);

        for (uint32_t i = 0; i < renderCount; ++i) {
            auto page = pdfDoc.GetPage(i);
            const auto sz = page.Size();
            winrt::Windows::Data::Pdf::PdfPageRenderOptions opts;
            const uint32_t destW = (sz.Width > 1.0f)
                ? (std::clamp)(targetWidthPx, 640u, 1920u)
                : 1200u;
            opts.DestinationWidth(destW);
            opts.BackgroundColor(winrt::Windows::UI::Color{255, 255, 255, 255});

            winrt::Windows::Storage::Streams::InMemoryRandomAccessStream pngStream;
            page.RenderToStreamAsync(pngStream, opts).get();

            const uint64_t pngSize64 = pngStream.Size();
            if (pngSize64 > 0 && pngSize64 <= 16ULL * 1024ULL * 1024ULL) {
                pngStream.Seek(0);
                const uint32_t pngSize = static_cast<uint32_t>(pngSize64);
                std::vector<uint8_t> pngBytes(pngSize);
                winrt::Windows::Storage::Streams::DataReader reader(pngStream);
                reader.LoadAsync(pngSize).get();
                reader.ReadBytes(winrt::array_view<uint8_t>(pngBytes.data(), pngBytes.data() + pngBytes.size()));
                (void)reader.DetachStream();

                std::string uri = encodePngBase64DataUri(pngBytes.data(), pngBytes.size());
                if (!uri.empty()) {
                    res.pageDataUris.push_back(std::move(uri));
                }
            }
        }

        res.ok = !res.pageDataUris.empty();
    } catch (const winrt::hresult_error& ex) {
        const uint32_t code = static_cast<uint32_t>(ex.code().value);
        if (code == 0x8007052Bu /* ERROR_WRONG_PASSWORD */ || rawPdfContainsEncryptDictionary(rawPdfBytes)) {
            res.passwordProtected = true;
        }
    } catch (...) {
        if (rawPdfContainsEncryptDictionary(rawPdfBytes)) {
            res.passwordProtected = true;
        }
    }

    winrt::clear_factory_cache();

    if (needUninit) {
        CoUninitialize();
    }
    return res;
}

} // namespace

SpreadsheetPreviewResult OfficeAndPdfPreview::extractXlsxPreview(
    const std::wstring& filePath,
    size_t maxSheets,
    size_t maxRowsPerSheet,
    size_t maxColsPerRow) {
    SpreadsheetPreviewResult result;
    std::vector<uint8_t> raw;
    if (!readFileBytesZeroLock(filePath, kMaxPreviewArchiveBytes, raw)) {
        return result;
    }
    if (raw.size() >= 8 && std::memcmp(raw.data(), kOle2Signature, 8) == 0) {
        result.encryptedOrUnsupported = isEncryptedOle2Container(raw);
        return result;
    }

    char* jsonStr = fkp_office_xlsx_preview_json(
        raw.data(), raw.size(), maxSheets, maxRowsPerSheet, maxColsPerRow);
    if (!jsonStr) return result;
    nlohmann::json j = nlohmann::json::parse(jsonStr, nullptr, false);
    fkp_free_string(jsonStr);
    if (j.is_discarded() || !j.is_object()) return result;

    result.ok = j.value("ok", false);
    result.truncatedSheets = j.value("truncatedSheets", false);
    result.totalSheetCount = j.value("totalSheetCount", size_t{0});
    if (auto sh = j.find("sheets"); sh != j.end() && sh->is_array()) {
        for (const auto& s : *sh) {
            if (!s.is_object()) continue;
            SpreadsheetSheetPreview sheet;
            sheet.name = s.value("name", std::string{});
            sheet.truncatedRows = s.value("truncatedRows", false);
            sheet.truncatedCols = s.value("truncatedCols", false);
            if (auto rows = s.find("rows"); rows != s.end() && rows->is_array()) {
                for (const auto& r : *rows) {
                    if (!r.is_array()) continue;
                    std::vector<std::string> rowVec;
                    rowVec.reserve(r.size());
                    for (const auto& c : r) {
                        rowVec.push_back(c.is_string() ? c.get<std::string>() : std::string{});
                    }
                    sheet.rows.push_back(std::move(rowVec));
                }
            }
            if (auto merges = s.find("merges"); merges != s.end() && merges->is_array()) {
                for (const auto& m : *merges) {
                    if (m.is_array() && m.size() == 4) {
                        sheet.merges.push_back({
                            m[0].get<uint32_t>(),
                            m[1].get<uint32_t>(),
                            m[2].get<uint32_t>(),
                            m[3].get<uint32_t>()
                        });
                    }
                }
            }
            if (auto widths = s.find("colWidths"); widths != s.end() && widths->is_array()) {
                for (const auto& w : *widths) {
                    if (w.is_number()) sheet.colWidths.push_back(w.get<double>());
                }
            }
            result.sheets.push_back(std::move(sheet));
        }
    }
    return result;
}

DocumentPreviewResult OfficeAndPdfPreview::extractDocxOrPptxPreview(
    const std::wstring& filePath,
    const std::string& lowerExt,
    size_t maxChars) {
    DocumentPreviewResult result;
    std::vector<uint8_t> raw;
    if (!readFileBytesZeroLock(filePath, kMaxPreviewArchiveBytes, raw)) {
        return result;
    }
    if (raw.size() >= 8 && std::memcmp(raw.data(), kOle2Signature, 8) == 0) {
        result.encryptedOrUnsupported = isEncryptedOle2Container(raw);
        return result;
    }

    char* jsonStr = fkp_office_docx_pptx_md_json(raw.data(), raw.size(), lowerExt.c_str(), maxChars);
    if (!jsonStr) return result;
    nlohmann::json j = nlohmann::json::parse(jsonStr, nullptr, false);
    fkp_free_string(jsonStr);
    if (j.is_discarded() || !j.is_object()) return result;

    result.ok = j.value("ok", false);
    result.truncated = j.value("truncated", false);
    result.emptyDocument = j.value("emptyDocument", false);
    result.hasInlineImageMarkers = j.value("hasInlineImageMarkers", false);
    result.markdownText = j.value("markdownText", std::string{});
    if (auto imgs = j.find("embeddedImages"); imgs != j.end() && imgs->is_array()) {
        for (const auto& img : *imgs) {
            if (img.is_string()) result.embeddedImages.push_back(img.get<std::string>());
        }
    }
    return result;
}

PresentationPreviewResult OfficeAndPdfPreview::extractPptxPresentationPreview(
    const std::wstring& filePath,
    size_t maxSlides) {
    PresentationPreviewResult result;
    std::vector<uint8_t> raw;
    if (!readFileBytesZeroLock(filePath, kMaxPreviewArchiveBytes, raw)) {
        return result;
    }
    if (raw.size() >= 8 && std::memcmp(raw.data(), kOle2Signature, 8) == 0) {
        result.encryptedOrUnsupported = isEncryptedOle2Container(raw);
        return result;
    }

    char* jsonStr = fkp_office_pptx_presentation_json(raw.data(), raw.size(), maxSlides);
    if (!jsonStr) return result;
    nlohmann::json j = nlohmann::json::parse(jsonStr, nullptr, false);
    fkp_free_string(jsonStr);
    if (j.is_discarded() || !j.is_object()) return result;

    result.ok = j.value("ok", false);
    result.truncated = j.value("truncated", false);
    result.emptyPresentation = j.value("emptyPresentation", false);
    result.slideAspectRatio = j.value("slideAspectRatio", 16.0 / 9.0);
    result.totalSlideCount = j.value("totalSlideCount", size_t{0});
    if (auto slides = j.find("slides"); slides != j.end() && slides->is_array()) {
        for (const auto& sl : *slides) {
            if (!sl.is_object()) continue;
            PresentationSlidePreview slide;
            slide.slideNumber = sl.value("slideNumber", 0);
            slide.title = sl.value("title", std::string{});
            slide.notes = sl.value("notes", std::string{});
            if (auto bb = sl.find("bodyBlocks"); bb != sl.end() && bb->is_array()) {
                for (const auto& b : *bb) {
                    if (b.is_string()) slide.bodyBlocks.push_back(b.get<std::string>());
                }
            }
            if (auto tbls = sl.find("tables"); tbls != sl.end() && tbls->is_array()) {
                for (const auto& t : *tbls) {
                    if (!t.is_array()) continue;
                    PresentationSlideTable tbl;
                    for (const auto& r : t) {
                        if (!r.is_array()) continue;
                        std::vector<std::string> rowVec;
                        for (const auto& c : r) {
                            rowVec.push_back(c.is_string() ? c.get<std::string>() : std::string{});
                        }
                        tbl.rows.push_back(std::move(rowVec));
                    }
                    slide.tables.push_back(std::move(tbl));
                }
            }
            if (auto imgs = sl.find("images"); imgs != sl.end() && imgs->is_array()) {
                for (const auto& im : *imgs) {
                    if (im.is_string()) slide.images.push_back(im.get<std::string>());
                }
            }
            result.slides.push_back(std::move(slide));
        }
    }
    return result;
}

DocumentPreviewResult OfficeAndPdfPreview::extractLegacyOfficePreview(
    const std::wstring& filePath,
    size_t maxChars) {
    DocumentPreviewResult result;
    PfnLoadIFilter loadIFilter = resolveLoadIFilter();
    if (!loadIFilter) {
        return result;
    }

    auto runExtract = [](const std::wstring& path, size_t maxC, PfnLoadIFilter fn) -> DocumentPreviewResult {
        DocumentPreviewResult out;
        const HRESULT hrCo = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        const bool needUninit = SUCCEEDED(hrCo);

        void* rawFilter = nullptr;
        if (SUCCEEDED(sehCallLoadIFilter(fn, path.c_str(), &rawFilter)) && rawFilter) {
            auto* pFilter = static_cast<IFilter*>(rawFilter);
            ULONG flags = 0;
            const ULONG initFlags =
                IFILTER_INIT_CANON_PARAGRAPHS |
                IFILTER_INIT_HARD_LINE_BREAKS |
                IFILTER_INIT_CANON_SPACES;
            if (SUCCEEDED(sehCallIFilterInit(pFilter, initFlags, &flags))) {
                std::wstring wideAcc;
                wideAcc.reserve(16384);
                WCHAR chunkBuf[8192];
                STAT_CHUNK stat{};
                while (wideAcc.size() < maxC) {
                    const HRESULT hrChunk = sehCallIFilterGetChunk(pFilter, &stat);
                    if (hrChunk != S_OK) break;
                    if ((stat.flags & CHUNK_TEXT) == 0) continue;

                    if (!wideAcc.empty() && wideAcc.back() != L'\n') {
                        wideAcc.push_back(L'\n');
                    }
                    while (wideAcc.size() < maxC) {
                        ULONG cwc = static_cast<ULONG>(std::size(chunkBuf));
                        const HRESULT hrText = sehCallIFilterGetText(pFilter, &cwc, chunkBuf);
                        if (SUCCEEDED(hrText) && cwc > 0) {
                            wideAcc.append(chunkBuf, cwc);
                        }
                        if (hrText == FILTER_S_LAST_TEXT || FAILED(hrText) || cwc == 0) {
                            break;
                        }
                    }
                }
                if (wideAcc.size() >= maxC) {
                    out.truncated = true;
                }
                out.markdownText = WinUtils::wstringToUtf8(wideAcc);
                while (!out.markdownText.empty() &&
                       std::isspace(static_cast<unsigned char>(out.markdownText.back()))) {
                    out.markdownText.pop_back();
                }
                out.ok = !out.markdownText.empty();
            }
            sehReleaseUnknown(pFilter);
        }

        if (needUninit) {
            CoUninitialize();
        }
        return out;
    };

    if (isCurrentThreadStaApartment()) {
        auto sharedRes = std::make_shared<DocumentPreviewResult>();
        std::thread mtaWorker([sharedRes, filePath, maxChars, loadIFilter, runExtract]() {
            *sharedRes = runExtract(filePath, maxChars, loadIFilter);
        });
        if (joinWorkerWhilePumpingSentMessages(mtaWorker, 5000)) {
            return std::move(*sharedRes);
        }
        return result;
    }
    return runExtract(filePath, maxChars, loadIFilter);
}

PdfPreviewResult OfficeAndPdfPreview::renderPdfPreviewPages(
    const std::wstring& filePath,
    uint32_t maxPages,
    uint32_t targetWidthPx) {
    PdfPreviewResult res;
    std::vector<uint8_t> rawPdf;
    if (!readFileBytesZeroLock(filePath, kMaxPreviewArchiveBytes, rawPdf) || rawPdf.size() < 5) {
        return res;
    }
    return renderPdfPreviewPagesFromMemory(rawPdf.data(), rawPdf.size(), maxPages, targetWidthPx);
}

PdfPreviewResult OfficeAndPdfPreview::renderPdfPreviewPagesFromMemory(
    const uint8_t* pdfBytes,
    size_t pdfSize,
    uint32_t maxPages,
    uint32_t targetWidthPx) {
    PdfPreviewResult res;
    if (!pdfBytes || pdfSize < 8) {
        return res;
    }

    std::vector<uint8_t> buffer(pdfBytes, pdfBytes + pdfSize);
    if (isCurrentThreadStaApartment()) {
        auto sharedRes = std::make_shared<PdfPreviewResult>();
        auto sharedBuf = std::make_shared<std::vector<uint8_t>>(std::move(buffer));
        std::thread mtaWorker([sharedRes, sharedBuf, maxPages, targetWidthPx]() {
            *sharedRes = rasterizePdfBufferOnMta(*sharedBuf, maxPages, targetWidthPx);
        });
        if (joinWorkerWhilePumpingSentMessages(mtaWorker, 8000)) {
            return std::move(*sharedRes);
        }
        return res;
    }
    return rasterizePdfBufferOnMta(buffer, maxPages, targetWidthPx);
}

PdfPreviewResult OfficeAndPdfPreview::renderAiOrEpsPreviewPages(
    const std::wstring& filePath,
    uint32_t maxPages,
    uint32_t targetWidthPx) {
    PdfPreviewResult res;
    std::vector<uint8_t> raw;
    if (!readFileBytesZeroLock(filePath, kMaxPreviewArchiveBytes, raw) || raw.size() < 8) {
        return res;
    }

    static constexpr size_t kMaxPdfHeaderScanBytes = 4ULL * 1024ULL * 1024ULL;
    const size_t scanLimit = (std::min)(raw.size(), kMaxPdfHeaderScanBytes);
    size_t pdfOffset = std::string::npos;
    for (size_t i = 0; i + 7 < scanLimit; ++i) {
        if (raw[i] == '%' && raw[i + 1] == 'P' && raw[i + 2] == 'D' &&
            raw[i + 3] == 'F' && raw[i + 4] == '-' &&
            std::isdigit(static_cast<unsigned char>(raw[i + 5])) &&
            raw[i + 6] == '.') {
            pdfOffset = i;
            break;
        }
    }
    if (pdfOffset == std::string::npos) {
        return res;
    }

    const uint8_t* sliceStart = raw.data() + pdfOffset;
    const size_t sliceLen = raw.size() - pdfOffset;
    res = renderPdfPreviewPagesFromMemory(sliceStart, sliceLen, maxPages, targetWidthPx);
    if (res.ok || res.passwordProtected) {
        return res;
    }

    static constexpr char kEofMarker[] = "%%EOF";
    std::string_view pdfView(reinterpret_cast<const char*>(sliceStart), sliceLen);
    size_t searchFrom = 8;
    while (searchFrom < pdfView.size()) {
        const size_t eofPos = pdfView.find(kEofMarker, searchFrom);
        if (eofPos == std::string_view::npos) break;
        size_t cutLen = eofPos + (sizeof(kEofMarker) - 1);
        while (cutLen < pdfView.size() && (pdfView[cutLen] == '\r' || pdfView[cutLen] == '\n')) {
            ++cutLen;
        }
        if (cutLen < sliceLen) {
            auto retryRes = renderPdfPreviewPagesFromMemory(sliceStart, cutLen, maxPages, targetWidthPx);
            if (retryRes.ok || retryRes.passwordProtected) {
                return retryRes;
            }
        }
        searchFrom = eofPos + 5;
    }

    return res;
}

} // namespace tools3000::core
