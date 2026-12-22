#pragma once
// Single-source C ABI header for FuyuKit unified zero-dependency Rust P1 algorithm kernel (`fuyukit_algo_rs`).

#ifndef FUYUKIT_ALGO_FFI_H
#define FUYUKIT_ALGO_FFI_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

// ── Memory release helpers ───────────────────────────────────────────────────
void fka_free_bytes(uint8_t* ptr, size_t len);
void fka_free_u16(uint16_t* ptr, size_t len);

// ── Pinyin (single source of truth) ──────────────────────────────────────────
// Returns static NUL-terminated ASCII syllable pointer (never freed), or NULL.
const char* fka_pinyin_lookup_ascii(uint16_t ch);
uint16_t* fka_pinyin_build_initials(const uint16_t* text, size_t len, size_t* out_len);
uint16_t* fka_pinyin_build_full(const uint16_t* text, size_t len, size_t* out_len);
int32_t fka_pinyin_build_both(
    const uint16_t* text, size_t len,
    uint16_t** out_init, size_t* out_init_len,
    uint16_t** out_full, size_t* out_full_len);
uint16_t* fka_pinyin_get_initials_raw(const uint16_t* text, size_t len, size_t* out_len);
uint16_t* fka_pinyin_get_full_raw(const uint16_t* text, size_t len, size_t* out_len);

// ── TextExpanderMatcher ──────────────────────────────────────────────────────
typedef struct FkaTextExpander FkaTextExpander;

typedef struct FkaLocalDateTime {
    int32_t year;
    int32_t month;
    int32_t day;
    int32_t hour;
    int32_t minute;
    int32_t second;
    int32_t weekday;
    int64_t unix_seconds;
} FkaLocalDateTime;

typedef size_t (*FkaUuidCallback)(void* ctx, uint16_t* out_buf, size_t cap);

FkaTextExpander* fka_te_create(void);
FkaTextExpander* fka_te_clone(const FkaTextExpander* h);
void fka_te_destroy(FkaTextExpander* h);
void fka_te_clear_rules(FkaTextExpander* h);
void fka_te_add_rule_utf8(
    FkaTextExpander* h,
    uint32_t rule_index,
    const char* trig_utf8,
    size_t trig_len,
    int32_t mode,
    int32_t case_sensitive,
    int32_t fullwidth_sensitive);
void fka_te_finalize_rules(FkaTextExpander* h);
int32_t fka_te_push_char(
    FkaTextExpander* h,
    uint16_t ch,
    uint32_t* out_rule_index,
    size_t* out_erase_count,
    uint16_t* out_delim_char,
    int32_t* out_triggered_by_delim);
void fka_te_backspace(FkaTextExpander* h);
void fka_te_clear_buffer(FkaTextExpander* h);
const uint16_t* fka_te_buffer_utf16(const FkaTextExpander* h, size_t* out_len);
size_t fka_te_active_rule_count(const FkaTextExpander* h);

uint16_t* fka_te_expand_template(
    const uint16_t* repl, size_t repl_len,
    FkaLocalDateTime now,
    const uint16_t* clip, size_t clip_len,
    const uint16_t* user, size_t user_len,
    const char* locale_utf8, size_t locale_len,
    size_t max_clip_chars,
    FkaUuidCallback uuid_cb, void* uuid_ctx,
    size_t* out_len, size_t* out_move_left_steps);

int32_t fka_te_template_uses_clipboard(const uint16_t* repl, size_t repl_len);
int32_t fka_te_is_fast_direct_unicode(const uint16_t* text, size_t len);
uint16_t* fka_te_utf8_to_utf16(const char* utf8, size_t len, size_t* out_len);
char* fka_te_utf16_to_utf8(const uint16_t* utf16, size_t len, size_t* out_len);
size_t fka_te_count_editor_steps(const uint16_t* text, size_t len);
uint16_t fka_te_fold_halfwidth(uint16_t ch);
uint16_t fka_te_fold_case(uint16_t ch);
int32_t fka_te_is_word_char(uint16_t ch);
int64_t fka_te_days_from_civil(int32_t y, int32_t m, int32_t d);
int32_t fka_te_compute_weekday(int32_t y, int32_t m, int32_t d);
int32_t fka_te_try_parse_date_offset(const uint16_t* token, size_t len, int32_t* out_delta);
uint16_t* fka_te_normalize_rule_utf16(
    const uint16_t* input,
    size_t len,
    int32_t case_sensitive,
    int32_t fullwidth_sensitive,
    size_t* out_len);
uint16_t* fka_te_fallback_uuid_v4(uint64_t seed, size_t* out_len);

// ── SearchTextMatcher ────────────────────────────────────────────────────────
typedef struct FkaWordBoundaryMatch {
    uint8_t matched;
    uint8_t from_first_word;
    uint8_t contiguous;
    uint8_t covers_all_words;
    uint8_t full_last_word;
    uint8_t matched_words;
    uint8_t skipped_words;
} FkaWordBoundaryMatch;

size_t fka_st_fold_latin_to_ascii(uint32_t cp, char out_two[2], int32_t* out_is_upper);
char* fka_st_compact_alnum_lower(const char* utf8, size_t len, size_t* out_len);
uint8_t fka_st_hanzi_pinyin_initial(uint16_t ch);
char* fka_st_extract_boundary_words_nul(const char* utf8, size_t len, size_t* out_len);
FkaWordBoundaryMatch fka_st_match_word_boundary(
    const char* const* words,
    const size_t* word_lens,
    size_t word_count,
    const char* query,
    size_t query_len);

// ── OcrTableReconstructor ────────────────────────────────────────────────────
typedef struct FkaOcrTokenInput {
    const char* text;
    size_t text_len;
    int32_t x;
    int32_t y;
    int32_t w;
    int32_t h;
} FkaOcrTokenInput;

char* fka_ocr_sanitize_tsv_cell(const char* utf8, size_t len, size_t* out_len);
int32_t fka_ocr_is_separator_noise(const char* utf8, size_t len);
char* fka_ocr_escape_html(const char* utf8, size_t len, size_t* out_len);
char* fka_ocr_build_cf_html(const char* frag_utf8, size_t frag_len, size_t* out_len);
uint8_t* fka_ocr_reconstruct_table_packed(
    const FkaOcrTokenInput* tokens,
    size_t count,
    int32_t* out_is_table,
    size_t* out_rows,
    size_t* out_cols,
    size_t* out_len);

#ifdef __cplusplus
}
#endif

#endif // FUYUKIT_ALGO_FFI_H
