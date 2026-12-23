#pragma once
// ─────────────────────────────────────────────────────────────────────────────
// SearchTextMatcher.h — Thin wrapper over Rust `fuyukit_algo_rs`
//
// Diacritic folding, boundary word splitting, unified Hanzi pinyin initial
// lookup (single source of truth), and Ordered Token-Prefix DP run in Rust
// (`src/algo_rs/src/search_text.rs`).
// ─────────────────────────────────────────────────────────────────────────────

#ifndef TOOLS3000_SEARCH_SEARCHTEXTMATCHER_H
#define TOOLS3000_SEARCH_SEARCHTEXTMATCHER_H

#include "algo_rs/FuyuKitAlgoFfi.h"

#include <cctype>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace tools3000::search::text_match {

inline constexpr size_t kMaxBoundaryWords = 20;
inline constexpr size_t kMaxBoundaryQueryLen = 48;

inline std::string_view trimAsciiView(std::string_view sv) noexcept {
    while (!sv.empty() && std::isspace(static_cast<unsigned char>(sv.front()))) {
        sv.remove_prefix(1);
    }
    while (!sv.empty() && std::isspace(static_cast<unsigned char>(sv.back()))) {
        sv.remove_suffix(1);
    }
    return sv;
}

inline std::string toLowerAscii(std::string_view text) {
    std::string out(text);
    for (char& ch : out) {
        if (ch >= 'A' && ch <= 'Z') {
            ch = static_cast<char>(ch - 'A' + 'a');
        }
    }
    return out;
}

inline bool isPureAscii(std::string_view text) noexcept {
    for (unsigned char ch : text) {
        if (ch >= 0x80) return false;
    }
    return true;
}

inline bool isCombiningDiacritic(wchar_t ch) noexcept {
    const uint32_t cp = static_cast<uint32_t>(ch);
    return cp >= 0x0300u && cp <= 0x036Fu;
}

inline size_t foldLatinCharToAscii(wchar_t ch, char out[2], bool& isUpperOut) noexcept {
    int32_t isUp = 0;
    const size_t n = fka_st_fold_latin_to_ascii(static_cast<uint32_t>(ch), out, &isUp);
    isUpperOut = (isUp != 0);
    return n;
}

inline std::string compactAlphaNumLower(std::string_view text) {
    if (text.empty()) return {};
    size_t outLen = 0;
    char* ptr = fka_st_compact_alnum_lower(text.data(), text.size(), &outLen);
    if (!ptr || outLen == 0) return {};
    std::string out(ptr, outLen);
    fka_free_bytes(reinterpret_cast<uint8_t*>(ptr), outLen);
    return out;
}

inline size_t matchColonPrefixLength(std::string_view trimmed, std::string_view asciiPrefix) noexcept {
    if (trimmed.size() <= asciiPrefix.size()) return 0;
    for (size_t i = 0; i < asciiPrefix.size(); ++i) {
        const char a = (trimmed[i] >= 'A' && trimmed[i] <= 'Z')
            ? static_cast<char>(trimmed[i] - 'A' + 'a')
            : trimmed[i];
        const char b = (asciiPrefix[i] >= 'A' && asciiPrefix[i] <= 'Z')
            ? static_cast<char>(asciiPrefix[i] - 'A' + 'a')
            : asciiPrefix[i];
        if (a != b) return 0;
    }
    const size_t pos = asciiPrefix.size();
    if (trimmed[pos] == ':') {
        return pos + 1;
    }
    if (pos + 3 <= trimmed.size() &&
        static_cast<unsigned char>(trimmed[pos]) == 0xEF &&
        static_cast<unsigned char>(trimmed[pos + 1]) == 0xBC &&
        static_cast<unsigned char>(trimmed[pos + 2]) == 0x9A) {
        return pos + 3;
    }
    return 0;
}

inline char hanziPinyinInitial(wchar_t wch) noexcept {
    return static_cast<char>(fka_st_hanzi_pinyin_initial(static_cast<uint16_t>(wch)));
}

inline std::vector<std::string> extractBoundaryWordsLower(std::string_view utf8Name) {
    std::vector<std::string> words;
    if (utf8Name.empty()) return words;
    size_t outLen = 0;
    char* ptr = fka_st_extract_boundary_words_nul(utf8Name.data(), utf8Name.size(), &outLen);
    if (!ptr || outLen == 0) return words;
    size_t start = 0;
    for (size_t i = 0; i <= outLen; ++i) {
        if (i == outLen || ptr[i] == '\0') {
            if (i > start) {
                words.emplace_back(ptr + start, i - start);
            }
            start = i + 1;
        }
    }
    fka_free_bytes(reinterpret_cast<uint8_t*>(ptr), outLen);
    return words;
}

inline std::string buildInitialsAcronymFromWords(const std::vector<std::string>& words) {
    std::string out;
    out.reserve(words.size());
    for (const auto& w : words) {
        if (!w.empty()) {
            out.push_back(w.front());
        }
    }
    return out;
}

inline std::string buildInitialsAcronym(std::string_view utf8Name) {
    return buildInitialsAcronymFromWords(extractBoundaryWordsLower(utf8Name));
}

struct WordBoundaryMatch {
    bool matched = false;
    bool fromFirstWord = false;
    bool contiguous = false;
    bool coversAllWords = false;
    bool fullLastWord = false;
    uint8_t matchedWords = 0;
    uint8_t skippedWords = 0;
};

inline WordBoundaryMatch matchWordBoundaryPrefix(
    const std::vector<std::string>& words,
    std::string_view compactAsciiQuery) noexcept {
    WordBoundaryMatch out{};
    if (words.empty() || compactAsciiQuery.size() < 2) {
        return out;
    }
    const size_t n = words.size() < kMaxBoundaryWords ? words.size() : kMaxBoundaryWords;
    const char* ptrs[kMaxBoundaryWords]{};
    size_t lens[kMaxBoundaryWords]{};
    for (size_t i = 0; i < n; ++i) {
        ptrs[i] = words[i].data();
        lens[i] = words[i].size();
    }
    const FkaWordBoundaryMatch r = fka_st_match_word_boundary(
        ptrs, lens, n, compactAsciiQuery.data(), compactAsciiQuery.size());
    out.matched = (r.matched != 0);
    out.fromFirstWord = (r.from_first_word != 0);
    out.contiguous = (r.contiguous != 0);
    out.coversAllWords = (r.covers_all_words != 0);
    out.fullLastWord = (r.full_last_word != 0);
    out.matchedWords = r.matched_words;
    out.skippedWords = r.skipped_words;
    return out;
}

inline int scoreWordBoundaryMatch(const WordBoundaryMatch& m) noexcept {
    if (!m.matched) return 0;
    if (m.coversAllWords && m.fullLastWord) return 935;
    if (m.coversAllWords) return 910;
    if (m.fromFirstWord && m.contiguous && m.fullLastWord) return 900;
    if (m.fromFirstWord && m.contiguous) return 875;
    if (m.contiguous && m.fullLastWord) return 855;
    if (m.contiguous) return 820;
    if (m.fromFirstWord && m.skippedWords == 1) return 760;
    if (m.skippedWords <= 1) return 720;
    return 680;
}

}  // namespace tools3000::search::text_match

#endif  // TOOLS3000_SEARCH_SEARCHTEXTMATCHER_H
