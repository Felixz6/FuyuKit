// ─────────────────────────────────────────────────────────────────────────────
// OcrTableReconstructor.cpp — Thin C++ wrapper over Rust `fuyukit_algo_rs`
//
// Grid clustering, 1D corridor stitching, column merging, HTML escaping,
// TSV sanitization, and CF_HTML payload generation live in `src/algo_rs/src/ocr_table.rs`.
// Win32 clipboard transactions and `OcrEngine` char-box expansion stay here.
// ─────────────────────────────────────────────────────────────────────────────

#include "ocr/OcrTableReconstructor.h"
#include "algo_rs/FuyuKitAlgoFfi.h"
#include "core/logger/Logger.h"
#include "core/utils/WinUtils.h"

#include <algorithm>
#include <climits>
#include <cstdint>
#include <cstring>
#include <utility>

namespace tools3000::ocr {

namespace {

std::string takeOwnedString(char* ptr, size_t len) {
    if (!ptr || len == 0) return {};
    std::string out(ptr, len);
    fka_free_bytes(reinterpret_cast<uint8_t*>(ptr), len);
    return out;
}

std::string sanitizeTsvCell(std::string_view sv) {
    if (sv.empty()) return {};
    size_t outLen = 0;
    char* ptr = fka_ocr_sanitize_tsv_cell(sv.data(), sv.size(), &outLen);
    return takeOwnedString(ptr, outLen);
}

bool isPureSeparatorNoiseToken(std::string_view sv) noexcept {
    if (sv.empty()) return true;
    return fka_ocr_is_separator_noise(sv.data(), sv.size()) != 0;
}

struct CellTokenOwned {
    std::string text;
    cv::Rect box;
};

std::vector<CellTokenOwned> expandBlocksToCellTokens(const std::vector<OcrResult>& blocks) {
    std::vector<CellTokenOwned> tokens;
    tokens.reserve(blocks.size() * 2);

    for (const auto& blk : blocks) {
        if (blk.text.empty()) continue;

        if (blk.text.find('\t') == std::string::npos) {
            std::string cleaned = sanitizeTsvCell(blk.text);
            if (!cleaned.empty() && !isPureSeparatorNoiseToken(cleaned)) {
                cv::Rect safeBox = blk.box;
                if (safeBox.width <= 0) safeBox.width = 1;
                if (safeBox.height <= 0) safeBox.height = 16;
                tokens.push_back(CellTokenOwned{std::move(cleaned), safeBox});
            }
            continue;
        }

        const auto cps = OcrEngine::splitUtf8Codepoints(blk.text);
        std::vector<cv::Rect> cboxes = blk.charBoxes;
        if (cboxes.size() != cps.size()) {
            cboxes = OcrEngine::buildProportionalCharBoxes(blk.text, blk.box);
        }

        std::string curSeg;
        int minX = INT_MAX, minY = INT_MAX, maxX = INT_MIN, maxY = INT_MIN;
        bool hasRect = false;

        auto flushSegment = [&]() {
            std::string cleaned = sanitizeTsvCell(curSeg);
            if (!cleaned.empty() && !isPureSeparatorNoiseToken(cleaned)) {
                cv::Rect segBox = hasRect
                    ? cv::Rect(minX, minY, (std::max)(1, maxX - minX), (std::max)(1, maxY - minY))
                    : blk.box;
                tokens.push_back(CellTokenOwned{std::move(cleaned), segBox});
            }
            curSeg.clear();
            minX = INT_MAX;
            minY = INT_MAX;
            maxX = INT_MIN;
            maxY = INT_MIN;
            hasRect = false;
        };

        for (size_t i = 0; i < cps.size(); ++i) {
            if (cps[i] == "\t") {
                flushSegment();
                continue;
            }
            curSeg += cps[i];
            if (i < cboxes.size() && cps[i] != " ") {
                const cv::Rect& cb = cboxes[i];
                minX = (std::min)(minX, cb.x);
                minY = (std::min)(minY, cb.y);
                maxX = (std::max)(maxX, cb.x + (std::max)(1, cb.width));
                maxY = (std::max)(maxY, cb.y + (std::max)(1, cb.height));
                hasRect = true;
            }
        }
        flushSegment();
    }

    return tokens;
}

} // namespace

std::string OcrTableGrid::toTsv(const char* lineEnding) const {
    if (!isTable || cells.empty() || colCount == 0) return {};
    const char* eol = (lineEnding != nullptr) ? lineEnding : "\r\n";

    std::string out;
    for (size_t r = 0; r < cells.size(); ++r) {
        if (r > 0) out += eol;
        const auto& row = cells[r];
        for (size_t c = 0; c < colCount; ++c) {
            if (c > 0) out.push_back('\t');
            if (c < row.size()) {
                out += sanitizeTsvCell(row[c]);
            }
        }
    }
    return out;
}

std::string OcrTableGrid::toHtmlTable() const {
    if (!isTable || cells.empty() || colCount == 0) return {};

    std::string html = "<table border=\"1\" cellspacing=\"0\" cellpadding=\"4\" style=\"border-collapse:collapse;\"><tbody>";
    for (size_t r = 0; r < cells.size(); ++r) {
        html += "<tr>";
        const auto& row = cells[r];
        for (size_t c = 0; c < colCount; ++c) {
            html += "<td>";
            if (c < row.size()) {
                html += OcrTableReconstructor::escapeHtml(sanitizeTsvCell(row[c]));
            }
            html += "</td>";
        }
        html += "</tr>";
    }
    html += "</tbody></table>";
    return html;
}

std::string OcrTableReconstructor::escapeHtml(std::string_view text) {
    if (text.empty()) return {};
    size_t outLen = 0;
    char* ptr = fka_ocr_escape_html(text.data(), text.size(), &outLen);
    return takeOwnedString(ptr, outLen);
}

std::string OcrTableReconstructor::buildCfHtmlClipboardPayload(std::string_view htmlFragment) {
    size_t outLen = 0;
    char* ptr = fka_ocr_build_cf_html(htmlFragment.data(), htmlFragment.size(), &outLen);
    return takeOwnedString(ptr, outLen);
}

OcrTableGrid OcrTableReconstructor::reconstruct(const std::vector<OcrResult>& blocks) {
    OcrTableGrid result{};
    const std::vector<CellTokenOwned> tokens = expandBlocksToCellTokens(blocks);
    if (tokens.size() < OcrTableConstants::kMinTableRows * OcrTableConstants::kMinTableCols) {
        return result;
    }

    std::vector<FkaOcrTokenInput> ffiTokens;
    ffiTokens.reserve(tokens.size());
    for (const auto& t : tokens) {
        ffiTokens.push_back(FkaOcrTokenInput{
            t.text.data(), t.text.size(), t.box.x, t.box.y, t.box.width, t.box.height});
    }

    int32_t isTable = 0;
    size_t rows = 0;
    size_t cols = 0;
    size_t packedLen = 0;
    uint8_t* packed = fka_ocr_reconstruct_table_packed(
        ffiTokens.data(), ffiTokens.size(), &isTable, &rows, &cols, &packedLen);
    if (!isTable || !packed || packedLen == 0 || rows == 0 || cols == 0) {
        if (packed && packedLen > 0) fka_free_bytes(packed, packedLen);
        return result;
    }

    result.isTable = true;
    result.rowCount = rows;
    result.colCount = cols;
    result.cells.assign(rows, std::vector<std::string>(cols));

    size_t off = 0;
    for (size_t r = 0; r < rows; ++r) {
        for (size_t c = 0; c < cols; ++c) {
            if (off + 4 > packedLen) break;
            uint32_t blen = 0;
            std::memcpy(&blen, packed + off, 4);
            off += 4;
            if (off + blen > packedLen) break;
            result.cells[r][c].assign(reinterpret_cast<const char*>(packed + off), blen);
            off += blen;
        }
    }
    fka_free_bytes(packed, packedLen);
    return result;
}

bool OcrTableReconstructor::hasTableStructure(const std::vector<OcrResult>& blocks) {
    return reconstruct(blocks).isTable;
}

bool OcrTableReconstructor::copyTableToClipboard(const OcrTableGrid& grid, HWND owner) {
    if (!grid.isTable || grid.cells.empty() || grid.colCount == 0) {
        return false;
    }

    const std::string tsvUtf8 = grid.toTsv("\r\n");
    const std::wstring tsvWide = tools3000::core::WinUtils::utf8ToWstring(tsvUtf8);
    const std::string htmlTable = grid.toHtmlTable();
    const std::string cfHtmlBytes = buildCfHtmlClipboardPayload(htmlTable);

    const UINT cfHtmlFormat = RegisterClipboardFormatW(L"HTML Format");

    bool opened = false;
    for (int retry = 0; retry < 15; ++retry) {
        if (OpenClipboard(owner)) {
            opened = true;
            break;
        }
        Sleep(8);
    }
    if (!opened) {
        LOG_WARN("OcrTableReconstructor: failed to open clipboard for table write");
        return false;
    }

    EmptyClipboard();
    bool wroteAny = false;

    if (cfHtmlFormat != 0 && !cfHtmlBytes.empty()) {
        const size_t htmlBufSize = cfHtmlBytes.size() + 1;
        if (HGLOBAL hHtml = GlobalAlloc(GMEM_MOVEABLE, htmlBufSize)) {
            if (auto* dst = static_cast<char*>(GlobalLock(hHtml))) {
                std::memcpy(dst, cfHtmlBytes.data(), cfHtmlBytes.size());
                dst[cfHtmlBytes.size()] = '\0';
                GlobalUnlock(hHtml);
                if (SetClipboardData(cfHtmlFormat, hHtml) != nullptr) {
                    wroteAny = true;
                } else {
                    GlobalFree(hHtml);
                }
            } else {
                GlobalFree(hHtml);
            }
        }
    }

    if (!tsvWide.empty()) {
        const size_t wideBytes = (tsvWide.size() + 1) * sizeof(wchar_t);
        if (HGLOBAL hWide = GlobalAlloc(GMEM_MOVEABLE, wideBytes)) {
            if (auto* dst = static_cast<wchar_t*>(GlobalLock(hWide))) {
                std::memcpy(dst, tsvWide.c_str(), wideBytes);
                GlobalUnlock(hWide);
                if (SetClipboardData(CF_UNICODETEXT, hWide) != nullptr) {
                    wroteAny = true;
                } else {
                    GlobalFree(hWide);
                }
            } else {
                GlobalFree(hWide);
            }
        }
    }

    CloseClipboard();
    return wroteAny;
}

} // namespace tools3000::ocr
