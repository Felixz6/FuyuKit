// ─────────────────────────────────────────────────────────────────────────────
// OcrParagraphMergePolicy.cpp — Thin C++ facade over Rust `fuyukit_algo_rs`
//
// 2D geometry / text dual-track paragraph merging, soft-wrap JSON/URL/path
// seamless joining, and raw-line alignment live in `src/algo_rs/src/ocr_layout.rs`.
// Win32 clipboard access and `OcrTextSource` policy stay here.
//
// 版权声明: Copyright (c) 2026 Yy1 (yuan278501381) & Tools3000 contributors.
// ─────────────────────────────────────────────────────────────────────────────

#include "ocr/OcrParagraphMergePolicy.h"
#include "algo_rs/FuyuKitAlgoFfi.h"
#include "core/utils/WinUtils.h"
#include "ocr/OcrEngine.h"

#include <cstdint>
#include <vector>

namespace tools3000::ocr {

namespace {

static_assert(sizeof(wchar_t) == sizeof(uint16_t), "Windows UTF-16 wchar_t expected");
static_assert(sizeof(int) == sizeof(int32_t), "32-bit int line map expected");

std::wstring takeOwnedWstring(uint16_t* ptr, size_t len) {
    if (!ptr || len == 0) return {};
    std::wstring out(reinterpret_cast<const wchar_t*>(ptr), len);
    fka_free_u16(ptr, len);
    return out;
}

void takeOwnedLineMap(int32_t* ptr, size_t len, std::vector<int>* dest) {
    if (!dest) {
        if (ptr && len > 0) fka_free_i32(ptr, len);
        return;
    }
    dest->clear();
    if (!ptr || len == 0) return;
    dest->assign(ptr, ptr + len);
    fka_free_i32(ptr, len);
}

std::vector<FkaOcrLayoutLineInput> packLayoutLines(const std::vector<OcrResult>& lines) {
    std::vector<FkaOcrLayoutLineInput> packed;
    packed.reserve(lines.size());
    for (const auto& ln : lines) {
        FkaOcrLayoutLineInput item{};
        item.text = ln.text.data();
        item.text_len = ln.text.size();
        item.x = ln.box.x;
        item.y = ln.box.y;
        item.w = ln.box.width;
        item.h = ln.box.height;
        item.layout_region_id = ln.layoutRegionId;
        packed.push_back(item);
    }
    return packed;
}

std::vector<uint8_t> packBlankFlags(const std::vector<bool>* explicitBlankBefore) {
    if (!explicitBlankBefore || explicitBlankBefore->empty()) return {};
    std::vector<uint8_t> flags(explicitBlankBefore->size(), 0);
    for (size_t i = 0; i < explicitBlankBefore->size(); ++i) {
        flags[i] = (*explicitBlankBefore)[i] ? 1u : 0u;
    }
    return flags;
}

} // namespace

bool alignRawTextWithOcrLines(std::string_view rawText,
                              const std::vector<OcrResult>& layoutLines,
                              std::vector<bool>* outExplicitBlankBefore) {
    if (outExplicitBlankBefore) outExplicitBlankBefore->assign(layoutLines.size(), false);
    if (layoutLines.empty()) return false;

    std::vector<FkaOcrTextSlice> slices;
    slices.reserve(layoutLines.size());
    for (const auto& ln : layoutLines) {
        slices.push_back(FkaOcrTextSlice{ln.text.data(), ln.text.size()});
    }

    std::vector<uint8_t> flags;
    uint8_t* flagsPtr = nullptr;
    if (outExplicitBlankBefore) {
        flags.assign(layoutLines.size(), 0);
        flagsPtr = flags.data();
    }

    const int32_t ok = fka_ocr_align_raw_text(
        rawText.data(), rawText.size(),
        slices.data(), slices.size(),
        flagsPtr);
    if (outExplicitBlankBefore) {
        for (size_t i = 0; i < flags.size(); ++i) {
            (*outExplicitBlankBefore)[i] = (flags[i] != 0);
        }
    }
    return ok != 0;
}

OcrPageText collectOcrPageText(const std::vector<OcrResult>& lines,
                               const std::vector<OcrQrResult>& qrCodes,
                               bool trailingCrlf) {
    OcrPageText result;
    auto appendItems = [&](const auto& items) {
        for (const auto& item : items) {
            if (!trailingCrlf && !result.text.empty()) result.text += "\r\n";
            result.text += item.text;
            if (trailingCrlf) result.text += "\r\n";
        }
    };
    appendItems(lines);
    if (isOcrBody(result.text, OcrTextSource::Body)) {
        result.source = OcrTextSource::Body;
        return result;
    }
    result.text.clear();
    appendItems(qrCodes);
    if (!result.text.empty()) {
        result.source = OcrTextSource::QrCode;
    }
    return result;
}

std::wstring smartMergeParagraphsText(const std::wstring& rawMultiLineText,
                                      std::vector<int>* lineToParagraph) {
    if (lineToParagraph) lineToParagraph->clear();
    if (rawMultiLineText.empty()) return {};

    int32_t* mapPtr = nullptr;
    size_t mapLen = 0;
    size_t outLen = 0;
    uint16_t* outPtr = fka_ocr_smart_merge_text_u16(
        reinterpret_cast<const uint16_t*>(rawMultiLineText.data()),
        rawMultiLineText.size(),
        lineToParagraph ? &mapPtr : nullptr,
        lineToParagraph ? &mapLen : nullptr,
        &outLen);
    takeOwnedLineMap(mapPtr, mapLen, lineToParagraph);
    return takeOwnedWstring(outPtr, outLen);
}

std::wstring smartMergeParagraphsWithLayout(const std::vector<OcrResult>& lines,
                                            std::vector<int>* lineToParagraph,
                                            const std::vector<bool>* explicitBlankBefore) {
    if (lineToParagraph) lineToParagraph->assign(lines.size(), -1);
    if (lines.empty()) return {};

    const auto packed = packLayoutLines(lines);
    const auto blanks = packBlankFlags(explicitBlankBefore);
    size_t outLen = 0;
    uint16_t* outPtr = fka_ocr_smart_merge_layout_u16(
        packed.data(), packed.size(),
        blanks.empty() ? nullptr : blanks.data(), blanks.size(),
        lineToParagraph ? reinterpret_cast<int32_t*>(lineToParagraph->data()) : nullptr,
        lineToParagraph ? lineToParagraph->size() : 0,
        &outLen);
    return takeOwnedWstring(outPtr, outLen);
}

std::wstring formatTextForLineBreakModeWithMap(const std::wstring& rawMultiLineText,
                                               std::string_view mode,
                                               std::vector<int>* lineToParagraph) {
    if (lineToParagraph) lineToParagraph->clear();
    if (rawMultiLineText.empty()) return {};

    const int32_t modeId = fka_ocr_normalize_line_break_mode(mode.data(), mode.size());
    int32_t* mapPtr = nullptr;
    size_t mapLen = 0;
    size_t outLen = 0;
    uint16_t* outPtr = fka_ocr_format_text_u16(
        reinterpret_cast<const uint16_t*>(rawMultiLineText.data()),
        rawMultiLineText.size(),
        modeId,
        lineToParagraph ? &mapPtr : nullptr,
        lineToParagraph ? &mapLen : nullptr,
        &outLen);
    takeOwnedLineMap(mapPtr, mapLen, lineToParagraph);
    return takeOwnedWstring(outPtr, outLen);
}

std::wstring formatLayoutForLineBreakModeWithMap(const std::vector<OcrResult>& lines,
                                                 std::string_view mode,
                                                 std::vector<int>* lineToParagraph,
                                                 const std::vector<bool>* explicitBlankBefore) {
    if (lineToParagraph) lineToParagraph->assign(lines.size(), -1);
    if (lines.empty()) return {};

    const int32_t modeId = fka_ocr_normalize_line_break_mode(mode.data(), mode.size());
    const auto packed = packLayoutLines(lines);
    const auto blanks = packBlankFlags(explicitBlankBefore);
    size_t outLen = 0;
    uint16_t* outPtr = fka_ocr_format_layout_u16(
        packed.data(), packed.size(),
        modeId,
        blanks.empty() ? nullptr : blanks.data(), blanks.size(),
        lineToParagraph ? reinterpret_cast<int32_t*>(lineToParagraph->data()) : nullptr,
        lineToParagraph ? lineToParagraph->size() : 0,
        &outLen);
    return takeOwnedWstring(outPtr, outLen);
}

std::string formatOcrTextForClipboardWithSource(const std::string& raw,
                                                OcrTextSource source,
                                                std::string_view lineBreakMode,
                                                const std::vector<OcrResult>* layoutLines) {
    if (!isOcrBody(raw, source)) return raw;
    const std::string normalized = OcrEngine::normalizeLineBreakMode(lineBreakMode);
    if (normalized == OcrEngine::kLineBreakModePreserve) return raw;
    std::vector<bool> explicitBlank;
    if (layoutLines != nullptr && !layoutLines->empty() &&
        normalized == OcrEngine::kLineBreakModeSmartMerge &&
        alignRawTextWithOcrLines(raw, *layoutLines, &explicitBlank)) {
        return tools3000::core::WinUtils::wstringToUtf8(
            smartMergeParagraphsWithLayout(*layoutLines, nullptr, &explicitBlank));
    }
    return OcrEngine::formatTextForLineBreakModeUtf8(raw, normalized);
}

bool copyOcrTextToClipboard(const std::string& raw,
                            OcrTextSource source,
                            const std::vector<OcrResult>* layoutLines) {
    if (raw.empty()) return false;
    const std::string formatted = formatOcrTextForClipboardWithSource(
        raw, source, OcrEngine::loadConfiguredLineBreakMode(), layoutLines);
    if (formatted.empty()) return false;
    return tools3000::core::WinUtils::copyToClipboard(formatted);
}

} // namespace tools3000::ocr
