#pragma once
// -----------------------------------------------------------------------------
// TextExpanderMatcher.h -- Thin C++20 wrapper over Rust `fuyukit_algo_rs`
//
// Core sliding-window matching, 8-locale fullwidth/halfwidth/case folding,
// word boundary guard, UTF-8/UTF-16 transcoding, and 14-macro single-pass
// template expansion run in memory-safe Rust (`src/algo_rs/src/text_expander.rs`).
// -----------------------------------------------------------------------------

#ifndef TOOLS3000_TEXT_EXPANDER_MATCHER_H
#define TOOLS3000_TEXT_EXPANDER_MATCHER_H

#include "algo_rs/FuyuKitAlgoFfi.h"
#include "text_expander/TextExpanderTypes.h"

#include <algorithm>
#include <cstdint>
#include <ctime>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace tools3000::text_expander {

/// 平台无关本地日期时间快照（便于单元测试注入确定性时间）
struct LocalDateTime {
    int year = 2026;
    int month = 1;
    int day = 1;
    int hour = 0;
    int minute = 0;
    int second = 0;
    int weekday = -1;       // 0=周日 .. 6=周六；若 < 0 则按公历年月日自动精确推导
    int64_t unixSeconds = 0; // 若 == 0 则按年月日时分秒自动推导 UTC 等效秒数
};

/// 丰富的动态宏展开上下文（支持 8 语种星期、系统用户名、UUID 生成器注入）
struct TemplateExpansionContext {
    LocalDateTime now{};
    std::wstring_view clipboardText{};
    std::wstring_view userName{};
    std::string_view localeCode{"en"};
    std::function<std::wstring()> uuidGenerator{};
    size_t maxClipboardChars = 4096;
};

/// 模板动态展开结果
struct ExpandedOutput {
    std::wstring text;
    size_t moveLeftSteps = 0;
};

/// 规则触发命中结果
struct MatchResult {
    TextExpanderRule rule;
    size_t eraseCount = 0;          // 需发送的 VK_BACK 次数（Immediate=trigger长度; Delimiter=trigger长度+1）
    wchar_t delimiterChar = L'\0';  // Delimiter 模式下触发的边界字符
    bool triggeredByDelimiter = false;
};

namespace detail {

inline wchar_t foldHalfwidthWide(wchar_t ch) noexcept {
    return static_cast<wchar_t>(fka_te_fold_halfwidth(static_cast<uint16_t>(ch)));
}

inline wchar_t foldCaseUnicodeWide(wchar_t ch) noexcept {
    return static_cast<wchar_t>(fka_te_fold_case(static_cast<uint16_t>(ch)));
}

inline bool isWordCharWide(wchar_t ch) noexcept {
    return fka_te_is_word_char(static_cast<uint16_t>(ch)) != 0;
}

inline std::wstring utf8ToUtf16(std::string_view utf8) {
    if (utf8.empty()) return {};
    size_t outLen = 0;
    uint16_t* ptr = fka_te_utf8_to_utf16(utf8.data(), utf8.size(), &outLen);
    if (!ptr || outLen == 0) return {};
    std::wstring out(reinterpret_cast<const wchar_t*>(ptr), outLen);
    fka_free_u16(ptr, outLen);
    return out;
}

inline std::string utf16ToUtf8(std::wstring_view utf16) {
    if (utf16.empty()) return {};
    size_t outLen = 0;
    char* ptr = fka_te_utf16_to_utf8(
        reinterpret_cast<const uint16_t*>(utf16.data()), utf16.size(), &outLen);
    if (!ptr || outLen == 0) return {};
    std::string out(ptr, outLen);
    fka_free_bytes(reinterpret_cast<uint8_t*>(ptr), outLen);
    return out;
}

inline size_t countEditorSteps(std::wstring_view text) noexcept {
    if (text.empty()) return 0;
    return fka_te_count_editor_steps(
        reinterpret_cast<const uint16_t*>(text.data()), text.size());
}

inline int64_t daysFromCivil(int y, int m, int d) noexcept {
    return fka_te_days_from_civil(y, m, d);
}

inline int computeWeekday(int y, int m, int d) noexcept {
    return fka_te_compute_weekday(y, m, d);
}

inline bool tryParseDateOffsetToken(std::wstring_view token, int& outDeltaDays) noexcept {
    int32_t delta = 0;
    if (fka_te_try_parse_date_offset(
            reinterpret_cast<const uint16_t*>(token.data()), token.size(), &delta)) {
        outDeltaDays = delta;
        return true;
    }
    outDeltaDays = 0;
    return false;
}

inline std::wstring normalizeRuleString(
    std::wstring_view input,
    bool caseSensitive,
    bool fullwidthSensitive) {
    if (input.empty()) return {};
    size_t outLen = 0;
    uint16_t* ptr = fka_te_normalize_rule_utf16(
        reinterpret_cast<const uint16_t*>(input.data()),
        input.size(),
        caseSensitive ? 1 : 0,
        fullwidthSensitive ? 1 : 0,
        &outLen);
    if (!ptr || outLen == 0) return {};
    std::wstring out(reinterpret_cast<const wchar_t*>(ptr), outLen);
    fka_free_u16(ptr, outLen);
    return out;
}

inline std::wstring toLowerWide(std::wstring_view input) {
    return normalizeRuleString(input, /*caseSensitive=*/false, /*fullwidthSensitive=*/true);
}

inline std::wstring fallbackDeterministicUuidV4(uint64_t seed) {
    size_t outLen = 0;
    uint16_t* ptr = fka_te_fallback_uuid_v4(seed, &outLen);
    if (!ptr || outLen == 0) return {};
    std::wstring out(reinterpret_cast<const wchar_t*>(ptr), outLen);
    fka_free_u16(ptr, outLen);
    return out;
}

}  // namespace detail

class TextExpanderMatcher {
public:
    static constexpr size_t kMaxBufferLength = 64;
    static constexpr size_t kDefaultMaxClipboardChars = 4096;

    TextExpanderMatcher() : m_handle(fka_te_create()) {}

    ~TextExpanderMatcher() {
        if (m_handle) {
            fka_te_destroy(m_handle);
            m_handle = nullptr;
        }
    }

    TextExpanderMatcher(const TextExpanderMatcher& other)
        : m_handle(fka_te_clone(other.m_handle)),
          m_rules(other.m_rules),
          m_bufferCache(other.m_bufferCache) {}

    TextExpanderMatcher& operator=(const TextExpanderMatcher& other) {
        if (this == &other) return *this;
        FkaTextExpander* cloned = fka_te_clone(other.m_handle);
        if (m_handle) fka_te_destroy(m_handle);
        m_handle = cloned;
        m_rules = other.m_rules;
        m_bufferCache = other.m_bufferCache;
        return *this;
    }

    TextExpanderMatcher(TextExpanderMatcher&& other) noexcept
        : m_handle(other.m_handle),
          m_rules(std::move(other.m_rules)),
          m_bufferCache(std::move(other.m_bufferCache)) {
        other.m_handle = nullptr;
    }

    TextExpanderMatcher& operator=(TextExpanderMatcher&& other) noexcept {
        if (this == &other) return *this;
        if (m_handle) fka_te_destroy(m_handle);
        m_handle = other.m_handle;
        other.m_handle = nullptr;
        m_rules = std::move(other.m_rules);
        m_bufferCache = std::move(other.m_bufferCache);
        return *this;
    }

    /// 重载规则列表：仅保留启用的有效规则，并按触发词长度降序稳定排序（最长匹配优先）
    void setRules(std::vector<TextExpanderRule> rules) {
        ensureHandle();
        m_rules.clear();
        m_rules.reserve(rules.size());
        fka_te_clear_rules(m_handle);
        for (auto& rule : rules) {
            if (!rule.enabled || rule.trigger.empty()) continue;
            const uint32_t idx = static_cast<uint32_t>(m_rules.size());
            fka_te_add_rule_utf8(
                m_handle,
                idx,
                rule.trigger.data(),
                rule.trigger.size(),
                static_cast<int32_t>(rule.mode),
                rule.caseSensitive ? 1 : 0,
                rule.fullwidthSensitive ? 1 : 0);
            m_rules.push_back(std::move(rule));
        }
        fka_te_finalize_rules(m_handle);
    }

    /// 推送单个键入字符并尝试匹配触发词
    std::optional<MatchResult> pushChar(wchar_t ch) {
        if (!m_handle || ch == L'\0') return std::nullopt;
        uint32_t ruleIdx = 0;
        size_t eraseCount = 0;
        uint16_t delimChar = 0;
        int32_t triggeredByDelim = 0;
        if (!fka_te_push_char(
                m_handle,
                static_cast<uint16_t>(ch),
                &ruleIdx,
                &eraseCount,
                &delimChar,
                &triggeredByDelim)) {
            return std::nullopt;
        }
        if (ruleIdx >= m_rules.size()) return std::nullopt;
        MatchResult res;
        res.rule = m_rules[ruleIdx];
        res.eraseCount = eraseCount;
        res.delimiterChar = static_cast<wchar_t>(delimChar);
        res.triggeredByDelimiter = (triggeredByDelim != 0);
        return res;
    }

    void backspace() noexcept {
        if (m_handle) fka_te_backspace(m_handle);
    }

    void clear() noexcept {
        if (m_handle) fka_te_clear_buffer(m_handle);
        m_bufferCache.clear();
    }

    const std::wstring& buffer() const noexcept {
        m_bufferCache.clear();
        if (m_handle) {
            size_t len = 0;
            const uint16_t* ptr = fka_te_buffer_utf16(m_handle, &len);
            if (ptr && len > 0) {
                m_bufferCache.assign(reinterpret_cast<const wchar_t*>(ptr), len);
            }
        }
        return m_bufferCache;
    }

    size_t activeRuleCount() const noexcept {
        return m_handle ? fka_te_active_rule_count(m_handle) : 0;
    }

    /// 获取当前系统本地日期时间快照
    static LocalDateTime currentLocalDateTime() noexcept {
        const std::time_t now = std::time(nullptr);
        std::tm localTm{};
#if defined(_WIN32)
        localtime_s(&localTm, &now);
#else
        localtime_r(&now, &localTm);
#endif
        LocalDateTime dt;
        dt.year = localTm.tm_year + 1900;
        dt.month = localTm.tm_mon + 1;
        dt.day = localTm.tm_mday;
        dt.hour = localTm.tm_hour;
        dt.minute = localTm.tm_min;
        dt.second = localTm.tm_sec;
        dt.weekday = localTm.tm_wday;
        dt.unixSeconds = static_cast<int64_t>(now);
        return dt;
    }

    /// 完整上下文动态宏单遍展开器（支持 14 类动态变量与 {{date+Nd}} / {{date-Nd}} 相对偏移）
    static ExpandedOutput expandTemplateWithContext(
        std::wstring_view replacement,
        const TemplateExpansionContext& ctx) {
        FkaLocalDateTime now{};
        now.year = ctx.now.year;
        now.month = ctx.now.month;
        now.day = ctx.now.day;
        now.hour = ctx.now.hour;
        now.minute = ctx.now.minute;
        now.second = ctx.now.second;
        now.weekday = ctx.now.weekday;
        now.unix_seconds = ctx.now.unixSeconds;

        FkaUuidCallback uuidCb = nullptr;
        void* uuidCtx = nullptr;
        if (ctx.uuidGenerator) {
            uuidCb = &uuidThunk;
            uuidCtx = const_cast<std::function<std::wstring()>*>(&ctx.uuidGenerator);
        }

        size_t outLen = 0;
        size_t moveLeft = 0;
        uint16_t* ptr = fka_te_expand_template(
            reinterpret_cast<const uint16_t*>(replacement.data()), replacement.size(),
            now,
            reinterpret_cast<const uint16_t*>(ctx.clipboardText.data()), ctx.clipboardText.size(),
            reinterpret_cast<const uint16_t*>(ctx.userName.data()), ctx.userName.size(),
            ctx.localeCode.data(), ctx.localeCode.size(),
            ctx.maxClipboardChars,
            uuidCb, uuidCtx,
            &outLen, &moveLeft);

        ExpandedOutput result;
        if (ptr && outLen > 0) {
            result.text.assign(reinterpret_cast<const wchar_t*>(ptr), outLen);
            fka_free_u16(ptr, outLen);
        }
        result.moveLeftSteps = moveLeft;
        return result;
    }

    static ExpandedOutput expandTemplate(
        std::wstring_view replacement,
        const LocalDateTime& now,
        std::wstring_view clipboardText,
        size_t maxClipboardChars = kDefaultMaxClipboardChars) {
        TemplateExpansionContext ctx;
        ctx.now = now;
        ctx.clipboardText = clipboardText;
        ctx.maxClipboardChars = maxClipboardChars;
        return expandTemplateWithContext(replacement, ctx);
    }

    static ExpandedOutput expandTemplateUtf8(
        std::string_view replacementUtf8,
        const LocalDateTime& now,
        std::string_view clipboardUtf8,
        size_t maxClipboardChars = kDefaultMaxClipboardChars) {
        return expandTemplate(
            detail::utf8ToUtf16(replacementUtf8),
            now,
            detail::utf8ToUtf16(clipboardUtf8),
            maxClipboardChars);
    }

    static void applyDelimiterRetention(ExpandedOutput& expanded, const MatchResult& match) {
        if (!match.triggeredByDelimiter || !match.rule.keepDelimiter || match.delimiterChar == L'\0') {
            return;
        }
        expanded.text.push_back(match.delimiterChar);
        if (expanded.moveLeftSteps > 0) {
            expanded.moveLeftSteps += 1;
        }
    }

    static bool templateUsesClipboard(std::wstring_view replacement) noexcept {
        if (replacement.empty()) return false;
        return fka_te_template_uses_clipboard(
            reinterpret_cast<const uint16_t*>(replacement.data()), replacement.size()) != 0;
    }

    static bool isFastDirectUnicodeCandidate(std::wstring_view expandedText) noexcept {
        return fka_te_is_fast_direct_unicode(
            reinterpret_cast<const uint16_t*>(expandedText.data()), expandedText.size()) != 0;
    }

private:
    static size_t uuidThunk(void* ctx, uint16_t* outBuf, size_t cap) {
        if (!ctx || !outBuf || cap == 0) return 0;
        const auto* fn = static_cast<const std::function<std::wstring()>*>(ctx);
        const std::wstring val = (*fn)();
        const size_t n = (std::min)(val.size(), cap);
        for (size_t i = 0; i < n; ++i) {
            outBuf[i] = static_cast<uint16_t>(val[i]);
        }
        return n;
    }

    void ensureHandle() {
        if (!m_handle) {
            m_handle = fka_te_create();
        }
    }

    FkaTextExpander* m_handle = nullptr;
    std::vector<TextExpanderRule> m_rules;
    mutable std::wstring m_bufferCache;
};

}  // namespace tools3000::text_expander

#endif  // TOOLS3000_TEXT_EXPANDER_MATCHER_H
