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
void fka_free_i32(int32_t* ptr, size_t len);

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

// ── OcrLayout / ParagraphMerge ───────────────────────────────────────────────
typedef struct FkaOcrRect {
    int32_t x;
    int32_t y;
    int32_t w;
    int32_t h;
} FkaOcrRect;

typedef struct FkaOcrTextSlice {
    const char* text;
    size_t text_len;
} FkaOcrTextSlice;

typedef struct FkaOcrLayoutLineInput {
    const char* text;
    size_t text_len;
    int32_t x;
    int32_t y;
    int32_t w;
    int32_t h;
    int32_t layout_region_id;
} FkaOcrLayoutLineInput;

// Returns 0 = preserve, 1 = smart_merge, 2 = single_line.
int32_t fka_ocr_normalize_line_break_mode(const char* raw, size_t len);
int32_t fka_ocr_should_seamless_join(
    const char* acc,
    size_t acc_len,
    const char* next,
    size_t next_len,
    const FkaOcrRect* prev_box,
    const FkaOcrRect* next_box);
int32_t fka_ocr_align_raw_text(
    const char* raw,
    size_t raw_len,
    const FkaOcrTextSlice* lines,
    size_t line_count,
    uint8_t* out_explicit_blank);
uint16_t* fka_ocr_smart_merge_text_u16(
    const uint16_t* raw,
    size_t raw_len,
    int32_t** out_map,
    size_t* out_map_len,
    size_t* out_len);
uint16_t* fka_ocr_format_text_u16(
    const uint16_t* raw,
    size_t raw_len,
    int32_t mode,
    int32_t** out_map,
    size_t* out_map_len,
    size_t* out_len);
uint16_t* fka_ocr_smart_merge_layout_u16(
    const FkaOcrLayoutLineInput* lines,
    size_t line_count,
    const uint8_t* explicit_blank,
    size_t blank_len,
    int32_t* out_map,
    size_t map_cap,
    size_t* out_len);
uint16_t* fka_ocr_format_layout_u16(
    const FkaOcrLayoutLineInput* lines,
    size_t line_count,
    int32_t mode,
    const uint8_t* explicit_blank,
    size_t blank_len,
    int32_t* out_map,
    size_t map_cap,
    size_t* out_len);

// ── GestureRecognizer ────────────────────────────────────────────────────────
typedef struct FkaTrackPoint {
    int32_t x;
    int32_t y;
} FkaTrackPoint;

typedef struct FkaDirectionSegment {
    uint8_t dir;
    uint8_t _pad[7];
    double length;
    double dx;
    double dy;
} FkaDirectionSegment;

typedef struct FkaShapeSamplePoint {
    double x;
    double y;
} FkaShapeSamplePoint;

typedef struct FkaCompiledPrototype {
    FkaShapeSamplePoint norm_poly[32];
    FkaShapeSamplePoint norm_arc[32];
    double template_straightness;
    uint8_t has_poly;
    uint8_t has_arc;
    uint8_t _pad[6];
} FkaCompiledPrototype;

typedef struct FkaCompiledTemplateInfo {
    size_t segment_count;
    double template_abs_turn_deg;
    FkaCompiledPrototype prototypes[4];
    size_t prototype_count;
} FkaCompiledTemplateInfo;

typedef struct FkaShapeMatchDiag {
    int32_t top1_index;
    int32_t top1_percent;
    int32_t top2_index;
    int32_t top2_percent;
    uint8_t rejected_by_ambiguity;
    uint8_t _pad[3];
} FkaShapeMatchDiag;

double fka_ges_clamp_dpi(double dpi_scale);
double fka_ges_scaled_min_seg_px(int32_t min_seg_dp, double dpi_scale);
uint8_t fka_ges_angle_to_dir(double angle_rad, double angle_tol_deg, uint8_t active_diag_mask);
int32_t fka_ges_is_advancing(
    uint8_t dir, int32_t peak_x, int32_t peak_y, int32_t cur_x, int32_t cur_y,
    double angle_tol_deg, uint8_t active_diag_mask);
int32_t fka_ges_is_adjacent_45(uint8_t a, uint8_t b);
void fka_ges_free_segments(FkaDirectionSegment* ptr, size_t count);
FkaDirectionSegment* fka_ges_simplify_segments(
    const FkaDirectionSegment* segs, size_t seg_count,
    const FkaTrackPoint* pts, size_t pt_count,
    double dpi_scale, double angle_tol_deg, uint8_t active_diag_mask,
    size_t* out_count);
char* fka_ges_refine_code(
    const char* code, size_t code_len,
    const FkaTrackPoint* pts, size_t pt_count,
    int32_t min_seg_dist, double dpi_scale, uint8_t active_diag_mask,
    size_t* out_len);
int32_t fka_ges_is_scribble_canceled(
    const uint8_t* dirs, size_t dir_count,
    const FkaTrackPoint* pts, size_t pt_count,
    double dpi_scale);
int32_t fka_ges_compile_shape_template(
    const char* bare_dir, size_t bare_len,
    FkaCompiledTemplateInfo* out_info);
int32_t fka_ges_compute_shape_similarity(
    const FkaTrackPoint* pts, size_t pt_count,
    const char* bare_dir, size_t bare_len);
int32_t fka_ges_match_compiled_shapes(
    const FkaTrackPoint* pts, size_t pt_count,
    const FkaCompiledTemplateInfo* infos,
    const char* const* bare_ptrs, const size_t* bare_lens, size_t count,
    int32_t threshold_percent, int32_t min_seg_dist, double dpi_scale,
    FkaShapeMatchDiag* out_diag);

// ── BrowserBookmarkIndex ─────────────────────────────────────────────────────
typedef struct FkaBmSlice {
    const char* ptr;
    size_t len;
} FkaBmSlice;

typedef struct FkaBookmarkScoreInput {
    FkaBmSlice title_lower;
    FkaBmSlice title_acronym_lower;
    FkaBmSlice host_lower;
    FkaBmSlice url_lower;
    FkaBmSlice folder_lower;
    FkaBmSlice folder_acronym_lower;
    size_t words_offset;
    size_t words_count;
    uint64_t date_added_micros;
} FkaBookmarkScoreInput;

typedef struct FkaBookmarkScoreHit {
    uint32_t index;
    int32_t score;
} FkaBookmarkScoreHit;

int32_t fka_bm_is_safe_http_url(const char* url, size_t len);
char* fka_bm_extract_host_lower(const char* url_lower, size_t len, size_t* out_len);
char* fka_bm_extract_origin_lower(const char* url, size_t len, size_t* out_len);
char* fka_bm_build_origin_prefixes_nul(const char* origin_lower, size_t len, size_t* out_len);
const char* fka_bm_detect_image_mime(const uint8_t* data, size_t len);
char* fka_bm_build_sqlite_file_uri(
    const char* utf8_path, size_t path_len,
    const char* query_flags, size_t flags_len,
    size_t* out_len);
int32_t fka_bm_should_skip_profile(const char* lower_dir, size_t len);
char* fka_bm_parse_query(
    const char* raw_query, size_t len,
    int32_t* out_is_explicit, size_t* out_len);
int32_t fka_bm_should_mix_general_query(const char* raw_query, size_t len);
void fka_bm_free_hits(FkaBookmarkScoreHit* ptr, size_t len);
FkaBookmarkScoreHit* fka_bm_score_entries(
    const FkaBookmarkScoreInput* entries, size_t entry_count,
    const FkaBmSlice* words, size_t total_word_count,
    const char* query, size_t query_len,
    size_t limit, int32_t min_score,
    size_t* out_hit_count);

// ── SearchExpression (cold-path parser) ──────────────────────────────────────
typedef struct FkaSeTokenSpan {
    uint32_t offset;
    uint32_t len;
    uint8_t quoted;
    uint8_t _pad[3];
} FkaSeTokenSpan;

typedef struct FkaSeDateSpan {
    uint16_t start_year;
    uint16_t start_month;
    uint16_t start_day;
    uint16_t end_year;
    uint16_t end_month;
    uint16_t end_day;
} FkaSeDateSpan;

typedef struct FkaSeParsedDateModifier {
    int32_t kind;
    int32_t op;
    FkaSeDateSpan span1;
    FkaSeDateSpan span2;
} FkaSeParsedDateModifier;

typedef struct FkaSeParsedSizeClause {
    int32_t op;
    uint64_t min_bytes;
    uint64_t max_bytes;
} FkaSeParsedSizeClause;

// Returns index of U+FF1A to fold to ':', or -1.
ptrdiff_t fka_se_find_fw_colon_u16(const uint16_t* token, size_t len);
// Returns macro ID (0..5) or -1.
int32_t fka_se_match_category_macro_u16(const uint16_t* token, size_t len, size_t* out_prefix_len);
// Returns static NUL-separated lowercase ASCII extension list (never freed), or NULL.
const char* fka_se_macro_extensions_nul(int32_t macro_id, size_t* out_len);
void fka_se_free_tokens(FkaSeTokenSpan* ptr, size_t len);
int32_t fka_se_tokenize_query_u16(
    const uint16_t* query, size_t len,
    uint16_t** out_text_buf, size_t* out_text_len,
    FkaSeTokenSpan** out_tokens, size_t* out_token_count);
int32_t fka_se_days_in_month(int32_t year, int32_t month);
FkaSeParsedDateModifier fka_se_parse_date_modifier_u16(const uint16_t* spec, size_t len);
FkaSeParsedSizeClause fka_se_parse_size_clause_u16(const uint16_t* spec, size_t len);

// ── DeepOcrEngine (non-OpenCV helpers) ───────────────────────────────────────
typedef struct FkaCtcSpan {
    int32_t class_idx;
    int32_t start_step;
    int32_t end_step;
    int32_t peak_step;
    float peak_prob;
    float norm_left;
    float norm_right;
} FkaCtcSpan;

void fka_deep_ocr_free_ctc_spans(FkaCtcSpan* ptr, size_t len);
FkaCtcSpan* fka_deep_ocr_ctc_decode_spans(
    const float* data,
    size_t rows,
    size_t cols,
    float valid_width_ratio,
    float* out_valid_steps,
    size_t* out_span_count);
void fka_deep_ocr_ctc_compute_intervals(
    FkaCtcSpan* spans,
    size_t count,
    float valid_steps);
char* fka_deep_ocr_normalize_json_punct(
    const char* utf8,
    size_t len,
    int32_t* out_changed,
    size_t* out_len);

#ifdef __cplusplus
}
#endif

#endif // FUYUKIT_ALGO_FFI_H
