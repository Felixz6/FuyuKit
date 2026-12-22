//! C ABI boundary for `fuyukit_algo_rs`.
//! This is the only module in the crate allowed to use `unsafe`.

use std::ffi::c_char;
use std::ptr;
use std::slice;

use crate::bookmark::{
    build_origin_fallback_prefixes, build_sqlite_file_uri, detect_image_mime_cstr,
    extract_host_lower_from_lower_url, extract_origin_lower, is_safe_http_url,
    parse_bookmark_query, score_and_rank_bookmarks, should_mix_bookmarks_in_general_query,
    should_skip_chromium_profile_subdir, BookmarkScoreHit, BookmarkScoreView,
};
use crate::deep_ocr::{
    compute_ctc_char_intervals, decode_ctc_greedy_spans,
    normalize_structured_json_punctuation, CtcSpan,
};
use crate::gesture::{
    angle_rad_to_dir, clamp_dpi_scale, compile_single_shape_template,
    compute_scaled_min_segment_px, compute_shape_similarity, is_adjacent_45, is_advancing,
    is_scribble_canceled, match_compiled_shapes, refine_code_with_path,
    simplify_segments_detailed, CompiledTemplateInfo, DirectionSegment, ShapeMatchDiag, TrackPoint,
};
use crate::ocr_layout::{
    align_raw_text_with_ocr_lines, format_layout_for_line_break_mode_u16,
    format_text_for_line_break_mode_u16, normalize_line_break_mode,
    should_seamless_join_soft_wrapped_json_line, smart_merge_paragraphs_text_u16,
    smart_merge_paragraphs_with_layout_u16, OcrLayoutLine, OcrRect,
};
use crate::ocr_table::{
    build_cf_html_clipboard_payload, escape_html, is_pure_separator_noise_token,
    reconstruct_from_tokens, sanitize_tsv_cell, CellToken,
};
use crate::pinyin;
use crate::search_expr::{
    days_in_month, find_fullwidth_operator_colon_u16, macro_extensions_nul,
    match_category_macro_u16, parse_date_modifier_u16, parse_size_clause_u16,
    tokenize_and_expand_query_u16, ParsedDateModifier, ParsedSizeClause, TokenSpan,
};
use crate::search_text::{
    compact_alpha_num_lower, extract_boundary_words_lower, fold_latin_char_to_ascii,
    hanzi_pinyin_initial, match_word_boundary_prefix, WordBoundaryMatch,
};
use crate::text_expander::{
    compute_weekday, count_editor_steps, days_from_civil, expand_template_with_context,
    fallback_deterministic_uuid_v4, fold_case_unicode_u16, fold_halfwidth_u16,
    is_fast_direct_unicode_candidate, is_word_char_u16, normalize_rule_utf16,
    template_uses_clipboard, try_parse_date_offset_token, utf16_to_utf8, utf8_to_utf16,
    LocalDateTime, TextExpanderMatcher, TriggerMode,
};

const MAX_SLICE_BYTES: usize = 256 * 1024 * 1024;
const MAX_SLICE_U16: usize = 128 * 1024 * 1024;
const MAX_OCR_TOKENS: usize = 65_536;
const MAX_OCR_LAYOUT_LINES: usize = 65_536;
const MAX_BOOKMARK_ENTRIES: usize = 65_536;
const MAX_BOOKMARK_WORDS_TOTAL: usize = 1_048_576;
const MAX_CTC_ELEMS: usize = 64 * 1024 * 1024;
const MAX_CTC_SPANS: usize = 65_536;

#[inline]
unsafe fn slice_bytes<'a>(ptr: *const u8, len: usize) -> Option<&'a [u8]> {
    if len == 0 {
        return Some(&[]);
    }
    if ptr.is_null() || len > MAX_SLICE_BYTES {
        return None;
    }
    Some(unsafe { slice::from_raw_parts(ptr, len) })
}

#[inline]
unsafe fn slice_u16<'a>(ptr: *const u16, len: usize) -> Option<&'a [u16]> {
    if len == 0 {
        return Some(&[]);
    }
    if ptr.is_null() || len > MAX_SLICE_U16 {
        return None;
    }
    Some(unsafe { slice::from_raw_parts(ptr, len) })
}

fn leak_boxed_bytes(v: Vec<u8>, out_len: *mut usize) -> *mut u8 {
    let boxed = v.into_boxed_slice();
    let len = boxed.len();
    if !out_len.is_null() {
        unsafe { *out_len = len };
    }
    if len == 0 {
        return ptr::null_mut();
    }
    Box::into_raw(boxed) as *mut u8
}

fn leak_boxed_u16(v: Vec<u16>, out_len: *mut usize) -> *mut u16 {
    let boxed = v.into_boxed_slice();
    let len = boxed.len();
    if !out_len.is_null() {
        unsafe { *out_len = len };
    }
    if len == 0 {
        return ptr::null_mut();
    }
    Box::into_raw(boxed) as *mut u16
}

#[no_mangle]
pub unsafe extern "C" fn fka_free_bytes(ptr: *mut u8, len: usize) {
    if ptr.is_null() || len == 0 {
        return;
    }
    unsafe {
        let _ = Box::from_raw(slice::from_raw_parts_mut(ptr, len));
    }
}

fn leak_boxed_i32(v: Vec<i32>, out_len: *mut usize) -> *mut i32 {
    let boxed = v.into_boxed_slice();
    let len = boxed.len();
    if !out_len.is_null() {
        unsafe { *out_len = len };
    }
    if len == 0 {
        return ptr::null_mut();
    }
    Box::into_raw(boxed) as *mut i32
}

#[no_mangle]
pub unsafe extern "C" fn fka_free_u16(ptr: *mut u16, len: usize) {
    if ptr.is_null() || len == 0 {
        return;
    }
    unsafe {
        let _ = Box::from_raw(slice::from_raw_parts_mut(ptr, len));
    }
}

#[no_mangle]
pub unsafe extern "C" fn fka_free_i32(ptr: *mut i32, len: usize) {
    if ptr.is_null() || len == 0 {
        return;
    }
    unsafe {
        let _ = Box::from_raw(slice::from_raw_parts_mut(ptr, len));
    }
}

// ── Pinyin ───────────────────────────────────────────────────────────────────

#[no_mangle]
pub extern "C" fn fka_pinyin_lookup_ascii(ch: u16) -> *const c_char {
    match pinyin::lookup_syllable_cstr(ch) {
        Some(bytes) => bytes.as_ptr() as *const c_char,
        None => ptr::null(),
    }
}

#[no_mangle]
pub unsafe extern "C" fn fka_pinyin_build_initials(
    text: *const u16,
    len: usize,
    out_len: *mut usize,
) -> *mut u16 {
    let Some(s) = (unsafe { slice_u16(text, len) }) else {
        if !out_len.is_null() {
            unsafe { *out_len = 0 };
        }
        return ptr::null_mut();
    };
    let mut out = Vec::new();
    pinyin::build_normalized_initials(s, &mut out);
    leak_boxed_u16(out, out_len)
}

#[no_mangle]
pub unsafe extern "C" fn fka_pinyin_build_full(
    text: *const u16,
    len: usize,
    out_len: *mut usize,
) -> *mut u16 {
    let Some(s) = (unsafe { slice_u16(text, len) }) else {
        if !out_len.is_null() {
            unsafe { *out_len = 0 };
        }
        return ptr::null_mut();
    };
    let mut out = Vec::new();
    pinyin::build_normalized_full(s, &mut out);
    leak_boxed_u16(out, out_len)
}

#[no_mangle]
pub unsafe extern "C" fn fka_pinyin_build_both(
    text: *const u16,
    len: usize,
    out_init: *mut *mut u16,
    out_init_len: *mut usize,
    out_full: *mut *mut u16,
    out_full_len: *mut usize,
) -> i32 {
    if out_init.is_null() || out_full.is_null() {
        return 0;
    }
    let Some(s) = (unsafe { slice_u16(text, len) }) else {
        unsafe {
            *out_init = ptr::null_mut();
            *out_full = ptr::null_mut();
            if !out_init_len.is_null() { *out_init_len = 0; }
            if !out_full_len.is_null() { *out_full_len = 0; }
        }
        return 0;
    };
    let mut init = Vec::new();
    let mut full = Vec::new();
    pinyin::build_normalized_both(s, &mut init, &mut full);
    unsafe {
        *out_init = leak_boxed_u16(init, out_init_len);
        *out_full = leak_boxed_u16(full, out_full_len);
    }
    1
}

#[no_mangle]
pub unsafe extern "C" fn fka_pinyin_get_initials_raw(
    text: *const u16,
    len: usize,
    out_len: *mut usize,
) -> *mut u16 {
    let Some(s) = (unsafe { slice_u16(text, len) }) else {
        if !out_len.is_null() { unsafe { *out_len = 0 }; }
        return ptr::null_mut();
    };
    let mut out = Vec::new();
    pinyin::get_initials_raw(s, &mut out);
    leak_boxed_u16(out, out_len)
}

#[no_mangle]
pub unsafe extern "C" fn fka_pinyin_get_full_raw(
    text: *const u16,
    len: usize,
    out_len: *mut usize,
) -> *mut u16 {
    let Some(s) = (unsafe { slice_u16(text, len) }) else {
        if !out_len.is_null() { unsafe { *out_len = 0 }; }
        return ptr::null_mut();
    };
    let mut out = Vec::new();
    pinyin::get_full_pinyin_raw(s, &mut out);
    leak_boxed_u16(out, out_len)
}

// ── TextExpander ─────────────────────────────────────────────────────────────

#[repr(C)]
#[derive(Clone, Copy)]
pub struct FkaLocalDateTime {
    pub year: i32,
    pub month: i32,
    pub day: i32,
    pub hour: i32,
    pub minute: i32,
    pub second: i32,
    pub weekday: i32,
    pub unix_seconds: i64,
}

pub type FkaUuidCallback = Option<unsafe extern "C" fn(ctx: *mut core::ffi::c_void, out_buf: *mut u16, cap: usize) -> usize>;

#[no_mangle]
pub extern "C" fn fka_te_create() -> *mut TextExpanderMatcher {
    Box::into_raw(Box::new(TextExpanderMatcher::new()))
}

#[no_mangle]
pub unsafe extern "C" fn fka_te_clone(h: *const TextExpanderMatcher) -> *mut TextExpanderMatcher {
    if h.is_null() {
        return fka_te_create();
    }
    let cloned = unsafe { (*h).clone() };
    Box::into_raw(Box::new(cloned))
}

#[no_mangle]
pub unsafe extern "C" fn fka_te_destroy(h: *mut TextExpanderMatcher) {
    if !h.is_null() {
        unsafe {
            let _ = Box::from_raw(h);
        }
    }
}

#[no_mangle]
pub unsafe extern "C" fn fka_te_clear_rules(h: *mut TextExpanderMatcher) {
    if !h.is_null() {
        unsafe { (*h).clear_rules() };
    }
}

#[no_mangle]
pub unsafe extern "C" fn fka_te_add_rule_utf8(
    h: *mut TextExpanderMatcher,
    rule_index: u32,
    trig_utf8: *const c_char,
    trig_len: usize,
    mode: i32,
    case_sensitive: i32,
    fullwidth_sensitive: i32,
) {
    if h.is_null() {
        return;
    }
    let Some(bytes) = (unsafe { slice_bytes(trig_utf8 as *const u8, trig_len) }) else {
        return;
    };
    let trig_mode = if mode == 1 {
        TriggerMode::Delimiter
    } else {
        TriggerMode::Immediate
    };
    unsafe {
        (*h).add_rule_utf8(
            rule_index,
            bytes,
            trig_mode,
            case_sensitive != 0,
            fullwidth_sensitive != 0,
        );
    }
}

#[no_mangle]
pub unsafe extern "C" fn fka_te_finalize_rules(h: *mut TextExpanderMatcher) {
    if !h.is_null() {
        unsafe { (*h).finalize_rules() };
    }
}

#[no_mangle]
pub unsafe extern "C" fn fka_te_push_char(
    h: *mut TextExpanderMatcher,
    ch: u16,
    out_rule_index: *mut u32,
    out_erase_count: *mut usize,
    out_delim_char: *mut u16,
    out_triggered_by_delim: *mut i32,
) -> i32 {
    if h.is_null() {
        return 0;
    }
    match unsafe { (*h).push_char(ch) } {
        Some(hit) => {
            unsafe {
                if !out_rule_index.is_null() { *out_rule_index = hit.rule_index; }
                if !out_erase_count.is_null() { *out_erase_count = hit.erase_count; }
                if !out_delim_char.is_null() { *out_delim_char = hit.delimiter_char; }
                if !out_triggered_by_delim.is_null() {
                    *out_triggered_by_delim = if hit.triggered_by_delimiter { 1 } else { 0 };
                }
            }
            1
        }
        None => 0,
    }
}

#[no_mangle]
pub unsafe extern "C" fn fka_te_backspace(h: *mut TextExpanderMatcher) {
    if !h.is_null() {
        unsafe { (*h).backspace() };
    }
}

#[no_mangle]
pub unsafe extern "C" fn fka_te_clear_buffer(h: *mut TextExpanderMatcher) {
    if !h.is_null() {
        unsafe { (*h).clear_buffer() };
    }
}

#[no_mangle]
pub unsafe extern "C" fn fka_te_buffer_utf16(
    h: *const TextExpanderMatcher,
    out_len: *mut usize,
) -> *const u16 {
    if h.is_null() {
        if !out_len.is_null() { unsafe { *out_len = 0 }; }
        return ptr::null();
    }
    let buf = unsafe { (*h).buffer() };
    if !out_len.is_null() {
        unsafe { *out_len = buf.len() };
    }
    if buf.is_empty() { ptr::null() } else { buf.as_ptr() }
}

#[no_mangle]
pub unsafe extern "C" fn fka_te_active_rule_count(h: *const TextExpanderMatcher) -> usize {
    if h.is_null() { 0 } else { unsafe { (*h).active_rule_count() } }
}

#[no_mangle]
pub unsafe extern "C" fn fka_te_expand_template(
    repl: *const u16,
    repl_len: usize,
    now: FkaLocalDateTime,
    clip: *const u16,
    clip_len: usize,
    user: *const u16,
    user_len: usize,
    locale_utf8: *const c_char,
    locale_len: usize,
    max_clip_chars: usize,
    uuid_cb: FkaUuidCallback,
    uuid_ctx: *mut core::ffi::c_void,
    out_len: *mut usize,
    out_move_left_steps: *mut usize,
) -> *mut u16 {
    let Some(r) = (unsafe { slice_u16(repl, repl_len) }) else {
        if !out_len.is_null() { unsafe { *out_len = 0 }; }
        if !out_move_left_steps.is_null() { unsafe { *out_move_left_steps = 0 }; }
        return ptr::null_mut();
    };
    let c = unsafe { slice_u16(clip, clip_len) }.unwrap_or(&[]);
    let u = unsafe { slice_u16(user, user_len) }.unwrap_or(&[]);
    let loc_bytes = unsafe { slice_bytes(locale_utf8 as *const u8, locale_len) }.unwrap_or(b"en");
    let loc_str = core::str::from_utf8(loc_bytes).unwrap_or("en");
    let dt = LocalDateTime {
        year: now.year,
        month: now.month,
        day: now.day,
        hour: now.hour,
        minute: now.minute,
        second: now.second,
        weekday: now.weekday,
        unix_seconds: now.unix_seconds,
    };

    let mut uuid_closure = || -> Vec<u16> {
        let Some(cb) = uuid_cb else {
            return Vec::new();
        };
        let mut buf = vec![0u16; 128];
        let written = unsafe { cb(uuid_ctx, buf.as_mut_ptr(), buf.len()) };
        buf.truncate(written.min(buf.len()));
        buf
    };
    let gen_opt: Option<&mut dyn FnMut() -> Vec<u16>> = if uuid_cb.is_some() {
        Some(&mut uuid_closure)
    } else {
        None
    };

    let expanded = expand_template_with_context(r, dt, c, u, loc_str, max_clip_chars, gen_opt);
    if !out_move_left_steps.is_null() {
        unsafe { *out_move_left_steps = expanded.move_left_steps };
    }
    leak_boxed_u16(expanded.text, out_len)
}

#[no_mangle]
pub unsafe extern "C" fn fka_te_template_uses_clipboard(repl: *const u16, repl_len: usize) -> i32 {
    match unsafe { slice_u16(repl, repl_len) } {
        Some(s) => if template_uses_clipboard(s) { 1 } else { 0 },
        None => 0,
    }
}

#[no_mangle]
pub unsafe extern "C" fn fka_te_is_fast_direct_unicode(text: *const u16, len: usize) -> i32 {
    match unsafe { slice_u16(text, len) } {
        Some(s) => if is_fast_direct_unicode_candidate(s) { 1 } else { 0 },
        None => 0,
    }
}

#[no_mangle]
pub unsafe extern "C" fn fka_te_utf8_to_utf16(
    utf8: *const c_char,
    len: usize,
    out_len: *mut usize,
) -> *mut u16 {
    let Some(bytes) = (unsafe { slice_bytes(utf8 as *const u8, len) }) else {
        if !out_len.is_null() { unsafe { *out_len = 0 }; }
        return ptr::null_mut();
    };
    leak_boxed_u16(utf8_to_utf16(bytes), out_len)
}

#[no_mangle]
pub unsafe extern "C" fn fka_te_utf16_to_utf8(
    utf16: *const u16,
    len: usize,
    out_len: *mut usize,
) -> *mut c_char {
    let Some(u) = (unsafe { slice_u16(utf16, len) }) else {
        if !out_len.is_null() { unsafe { *out_len = 0 }; }
        return ptr::null_mut();
    };
    leak_boxed_bytes(utf16_to_utf8(u), out_len) as *mut c_char
}

#[no_mangle]
pub unsafe extern "C" fn fka_te_count_editor_steps(text: *const u16, len: usize) -> usize {
    match unsafe { slice_u16(text, len) } {
        Some(s) => count_editor_steps(s),
        None => 0,
    }
}

#[no_mangle]
pub extern "C" fn fka_te_fold_halfwidth(ch: u16) -> u16 {
    fold_halfwidth_u16(ch)
}

#[no_mangle]
pub extern "C" fn fka_te_fold_case(ch: u16) -> u16 {
    fold_case_unicode_u16(ch)
}

#[no_mangle]
pub extern "C" fn fka_te_is_word_char(ch: u16) -> i32 {
    if is_word_char_u16(ch) { 1 } else { 0 }
}

#[no_mangle]
pub extern "C" fn fka_te_days_from_civil(y: i32, m: i32, d: i32) -> i64 {
    days_from_civil(y, m, d)
}

#[no_mangle]
pub extern "C" fn fka_te_compute_weekday(y: i32, m: i32, d: i32) -> i32 {
    compute_weekday(y, m, d)
}

#[no_mangle]
pub unsafe extern "C" fn fka_te_try_parse_date_offset(
    token: *const u16,
    len: usize,
    out_delta: *mut i32,
) -> i32 {
    let Some(s) = (unsafe { slice_u16(token, len) }) else {
        return 0;
    };
    match try_parse_date_offset_token(s) {
        Some(delta) => {
            if !out_delta.is_null() { unsafe { *out_delta = delta }; }
            1
        }
        None => 0,
    }
}

#[no_mangle]
pub unsafe extern "C" fn fka_te_normalize_rule_utf16(
    input: *const u16,
    len: usize,
    case_sensitive: i32,
    fullwidth_sensitive: i32,
    out_len: *mut usize,
) -> *mut u16 {
    let Some(s) = (unsafe { slice_u16(input, len) }) else {
        if !out_len.is_null() { unsafe { *out_len = 0 }; }
        return ptr::null_mut();
    };
    leak_boxed_u16(
        normalize_rule_utf16(s, case_sensitive != 0, fullwidth_sensitive != 0),
        out_len,
    )
}

#[no_mangle]
pub unsafe extern "C" fn fka_te_fallback_uuid_v4(seed: u64, out_len: *mut usize) -> *mut u16 {
    let u: Vec<u16> = fallback_deterministic_uuid_v4(seed).encode_utf16().collect();
    leak_boxed_u16(u, out_len)
}

// ── SearchTextMatcher ────────────────────────────────────────────────────────

#[no_mangle]
pub unsafe extern "C" fn fka_st_fold_latin_to_ascii(
    cp: u32,
    out_two: *mut c_char,
    out_is_upper: *mut i32,
) -> usize {
    let (bytes, len, is_upper) = fold_latin_char_to_ascii(cp);
    if !out_is_upper.is_null() {
        unsafe { *out_is_upper = if is_upper { 1 } else { 0 } };
    }
    if !out_two.is_null() && len > 0 {
        unsafe {
            *out_two.add(0) = bytes[0] as c_char;
            if len > 1 {
                *out_two.add(1) = bytes[1] as c_char;
            }
        }
    }
    len
}

#[no_mangle]
pub unsafe extern "C" fn fka_st_compact_alnum_lower(
    utf8: *const c_char,
    len: usize,
    out_len: *mut usize,
) -> *mut c_char {
    let Some(bytes) = (unsafe { slice_bytes(utf8 as *const u8, len) }) else {
        if !out_len.is_null() { unsafe { *out_len = 0 }; }
        return ptr::null_mut();
    };
    leak_boxed_bytes(compact_alpha_num_lower(bytes), out_len) as *mut c_char
}

#[no_mangle]
pub extern "C" fn fka_st_hanzi_pinyin_initial(ch: u16) -> u8 {
    hanzi_pinyin_initial(ch)
}

#[no_mangle]
pub unsafe extern "C" fn fka_st_extract_boundary_words_nul(
    utf8: *const c_char,
    len: usize,
    out_len: *mut usize,
) -> *mut c_char {
    let Some(bytes) = (unsafe { slice_bytes(utf8 as *const u8, len) }) else {
        if !out_len.is_null() { unsafe { *out_len = 0 }; }
        return ptr::null_mut();
    };
    let words = extract_boundary_words_lower(bytes);
    let mut packed = Vec::new();
    for (idx, w) in words.iter().enumerate() {
        if idx > 0 {
            packed.push(0u8);
        }
        packed.extend_from_slice(w);
    }
    leak_boxed_bytes(packed, out_len) as *mut c_char
}

#[no_mangle]
pub unsafe extern "C" fn fka_st_match_word_boundary(
    words_ptr: *const *const c_char,
    word_lens_ptr: *const usize,
    word_count: usize,
    query_ptr: *const c_char,
    query_len: usize,
) -> WordBoundaryMatch {
    if word_count == 0 || words_ptr.is_null() || word_lens_ptr.is_null() {
        return WordBoundaryMatch::default();
    }
    let Some(q) = (unsafe { slice_bytes(query_ptr as *const u8, query_len) }) else {
        return WordBoundaryMatch::default();
    };
    let capped = word_count.min(crate::search_text::MAX_BOUNDARY_WORDS);
    let mut slices: Vec<&[u8]> = Vec::with_capacity(capped);
    for i in 0..capped {
        let wp = unsafe { *words_ptr.add(i) };
        let wl = unsafe { *word_lens_ptr.add(i) };
        let Some(ws) = (unsafe { slice_bytes(wp as *const u8, wl) }) else {
            return WordBoundaryMatch::default();
        };
        slices.push(ws);
    }
    match_word_boundary_prefix(&slices, q)
}

// ── OcrTableReconstructor ────────────────────────────────────────────────────

#[repr(C)]
pub struct FkaOcrTokenInput {
    pub text: *const c_char,
    pub text_len: usize,
    pub x: i32,
    pub y: i32,
    pub w: i32,
    pub h: i32,
}

#[no_mangle]
pub unsafe extern "C" fn fka_ocr_sanitize_tsv_cell(
    utf8: *const c_char,
    len: usize,
    out_len: *mut usize,
) -> *mut c_char {
    let Some(bytes) = (unsafe { slice_bytes(utf8 as *const u8, len) }) else {
        if !out_len.is_null() { unsafe { *out_len = 0 }; }
        return ptr::null_mut();
    };
    let s = String::from_utf8_lossy(bytes);
    leak_boxed_bytes(sanitize_tsv_cell(&s).into_bytes(), out_len) as *mut c_char
}

#[no_mangle]
pub unsafe extern "C" fn fka_ocr_is_separator_noise(utf8: *const c_char, len: usize) -> i32 {
    let Some(bytes) = (unsafe { slice_bytes(utf8 as *const u8, len) }) else {
        return 1;
    };
    let s = String::from_utf8_lossy(bytes);
    if is_pure_separator_noise_token(&s) { 1 } else { 0 }
}

#[no_mangle]
pub unsafe extern "C" fn fka_ocr_escape_html(
    utf8: *const c_char,
    len: usize,
    out_len: *mut usize,
) -> *mut c_char {
    let Some(bytes) = (unsafe { slice_bytes(utf8 as *const u8, len) }) else {
        if !out_len.is_null() { unsafe { *out_len = 0 }; }
        return ptr::null_mut();
    };
    let s = String::from_utf8_lossy(bytes);
    leak_boxed_bytes(escape_html(&s).into_bytes(), out_len) as *mut c_char
}

#[no_mangle]
pub unsafe extern "C" fn fka_ocr_build_cf_html(
    frag_utf8: *const c_char,
    frag_len: usize,
    out_len: *mut usize,
) -> *mut c_char {
    let Some(bytes) = (unsafe { slice_bytes(frag_utf8 as *const u8, frag_len) }) else {
        if !out_len.is_null() { unsafe { *out_len = 0 }; }
        return ptr::null_mut();
    };
    let s = String::from_utf8_lossy(bytes);
    leak_boxed_bytes(build_cf_html_clipboard_payload(&s).into_bytes(), out_len) as *mut c_char
}

/// Reconstructs a 2D table grid from pre-expanded OCR tokens.
/// Returns a packed buffer of `row_count * col_count` length-prefixed UTF-8 cells:
/// `[u32_le byte_len][bytes]...` in row-major order.
#[no_mangle]
pub unsafe extern "C" fn fka_ocr_reconstruct_table_packed(
    tokens_ptr: *const FkaOcrTokenInput,
    count: usize,
    out_is_table: *mut i32,
    out_rows: *mut usize,
    out_cols: *mut usize,
    out_len: *mut usize,
) -> *mut u8 {
    unsafe {
        if !out_is_table.is_null() { *out_is_table = 0; }
        if !out_rows.is_null() { *out_rows = 0; }
        if !out_cols.is_null() { *out_cols = 0; }
        if !out_len.is_null() { *out_len = 0; }
    }
    if tokens_ptr.is_null() || count == 0 || count > MAX_OCR_TOKENS {
        return ptr::null_mut();
    }
    let raw = unsafe { slice::from_raw_parts(tokens_ptr, count) };
    let mut tokens = Vec::with_capacity(count);
    for t in raw {
        let Some(bytes) = (unsafe { slice_bytes(t.text as *const u8, t.text_len) }) else {
            continue;
        };
        tokens.push(CellToken {
            text: String::from_utf8_lossy(bytes).into_owned(),
            x: t.x,
            y: t.y,
            w: t.w,
            h: t.h,
        });
    }
    let grid = reconstruct_from_tokens(tokens);
    if !grid.is_table {
        return ptr::null_mut();
    }
    let mut packed = Vec::new();
    for row in &grid.cells {
        for cell in row {
            let b = cell.as_bytes();
            let blen = b.len() as u32;
            packed.extend_from_slice(&blen.to_le_bytes());
            packed.extend_from_slice(b);
        }
    }
    unsafe {
        if !out_is_table.is_null() { *out_is_table = 1; }
        if !out_rows.is_null() { *out_rows = grid.row_count; }
        if !out_cols.is_null() { *out_cols = grid.col_count; }
    }
    leak_boxed_bytes(packed, out_len)
}

// ── OcrLayout / ParagraphMerge ───────────────────────────────────────────────

#[repr(C)]
#[derive(Clone, Copy)]
pub struct FkaOcrRect {
    pub x: i32,
    pub y: i32,
    pub w: i32,
    pub h: i32,
}

#[repr(C)]
pub struct FkaOcrTextSlice {
    pub text: *const c_char,
    pub text_len: usize,
}

#[repr(C)]
pub struct FkaOcrLayoutLineInput {
    pub text: *const c_char,
    pub text_len: usize,
    pub x: i32,
    pub y: i32,
    pub w: i32,
    pub h: i32,
    pub layout_region_id: i32,
}

#[no_mangle]
pub unsafe extern "C" fn fka_ocr_normalize_line_break_mode(raw: *const c_char, len: usize) -> i32 {
    let Some(bytes) = (unsafe { slice_bytes(raw as *const u8, len) }) else {
        return 0;
    };
    normalize_line_break_mode(bytes)
}

#[no_mangle]
pub unsafe extern "C" fn fka_ocr_should_seamless_join(
    acc: *const c_char,
    acc_len: usize,
    next: *const c_char,
    next_len: usize,
    prev_box: *const FkaOcrRect,
    next_box: *const FkaOcrRect,
) -> i32 {
    let Some(acc_bytes) = (unsafe { slice_bytes(acc as *const u8, acc_len) }) else {
        return 0;
    };
    let Some(next_bytes) = (unsafe { slice_bytes(next as *const u8, next_len) }) else {
        return 0;
    };
    let pb = if prev_box.is_null() {
        None
    } else {
        let r = unsafe { *prev_box };
        Some(OcrRect { x: r.x, y: r.y, w: r.w, h: r.h })
    };
    let nb = if next_box.is_null() {
        None
    } else {
        let r = unsafe { *next_box };
        Some(OcrRect { x: r.x, y: r.y, w: r.w, h: r.h })
    };
    if should_seamless_join_soft_wrapped_json_line(acc_bytes, next_bytes, pb, nb) { 1 } else { 0 }
}

#[no_mangle]
pub unsafe extern "C" fn fka_ocr_align_raw_text(
    raw: *const c_char,
    raw_len: usize,
    lines_ptr: *const FkaOcrTextSlice,
    line_count: usize,
    out_explicit_blank: *mut u8,
) -> i32 {
    if line_count == 0 || line_count > MAX_OCR_LAYOUT_LINES || lines_ptr.is_null() {
        return 0;
    }
    let Some(raw_bytes) = (unsafe { slice_bytes(raw as *const u8, raw_len) }) else {
        return 0;
    };
    let raw_lines = unsafe { slice::from_raw_parts(lines_ptr, line_count) };
    let mut slices: Vec<&[u8]> = Vec::with_capacity(line_count);
    for item in raw_lines {
        let Some(b) = (unsafe { slice_bytes(item.text as *const u8, item.text_len) }) else {
            return 0;
        };
        slices.push(b);
    }
    let aligned = if out_explicit_blank.is_null() {
        align_raw_text_with_ocr_lines(raw_bytes, &slices, None)
    } else {
        let flags = unsafe { slice::from_raw_parts_mut(out_explicit_blank, line_count) };
        align_raw_text_with_ocr_lines(raw_bytes, &slices, Some(flags))
    };
    if aligned { 1 } else { 0 }
}

#[no_mangle]
pub unsafe extern "C" fn fka_ocr_smart_merge_text_u16(
    raw: *const u16,
    raw_len: usize,
    out_map: *mut *mut i32,
    out_map_len: *mut usize,
    out_len: *mut usize,
) -> *mut u16 {
    unsafe {
        if !out_map.is_null() { *out_map = ptr::null_mut(); }
        if !out_map_len.is_null() { *out_map_len = 0; }
        if !out_len.is_null() { *out_len = 0; }
    }
    let Some(src) = (unsafe { slice_u16(raw, raw_len) }) else {
        return ptr::null_mut();
    };
    if src.is_empty() {
        return ptr::null_mut();
    }
    let want_map = !out_map.is_null();
    let (merged, map) = smart_merge_paragraphs_text_u16(src, want_map);
    if want_map {
        let ptr_m = leak_boxed_i32(map, out_map_len);
        unsafe { *out_map = ptr_m; }
    }
    leak_boxed_u16(merged, out_len)
}

#[no_mangle]
pub unsafe extern "C" fn fka_ocr_format_text_u16(
    raw: *const u16,
    raw_len: usize,
    mode: i32,
    out_map: *mut *mut i32,
    out_map_len: *mut usize,
    out_len: *mut usize,
) -> *mut u16 {
    unsafe {
        if !out_map.is_null() { *out_map = ptr::null_mut(); }
        if !out_map_len.is_null() { *out_map_len = 0; }
        if !out_len.is_null() { *out_len = 0; }
    }
    let Some(src) = (unsafe { slice_u16(raw, raw_len) }) else {
        return ptr::null_mut();
    };
    if src.is_empty() {
        return ptr::null_mut();
    }
    let want_map = !out_map.is_null();
    let (merged, map) = format_text_for_line_break_mode_u16(src, mode, want_map);
    if want_map {
        let ptr_m = leak_boxed_i32(map, out_map_len);
        unsafe { *out_map = ptr_m; }
    }
    leak_boxed_u16(merged, out_len)
}

unsafe fn marshal_layout_lines<'a>(
    lines_ptr: *const FkaOcrLayoutLineInput,
    line_count: usize,
) -> Option<Vec<OcrLayoutLine<'a>>> {
    if line_count == 0 || line_count > MAX_OCR_LAYOUT_LINES || lines_ptr.is_null() {
        return None;
    }
    let raw_lines = unsafe { slice::from_raw_parts(lines_ptr, line_count) };
    let mut lines = Vec::with_capacity(line_count);
    for item in raw_lines {
        let bytes = unsafe { slice_bytes(item.text as *const u8, item.text_len) }.unwrap_or(&[]);
        lines.push(OcrLayoutLine {
            text: bytes,
            box_rect: OcrRect { x: item.x, y: item.y, w: item.w, h: item.h },
            layout_region_id: item.layout_region_id,
        });
    }
    Some(lines)
}

#[no_mangle]
pub unsafe extern "C" fn fka_ocr_smart_merge_layout_u16(
    lines_ptr: *const FkaOcrLayoutLineInput,
    line_count: usize,
    explicit_blank: *const u8,
    blank_len: usize,
    out_map: *mut i32,
    map_cap: usize,
    out_len: *mut usize,
) -> *mut u16 {
    if !out_len.is_null() {
        unsafe { *out_len = 0; }
    }
    let Some(lines) = (unsafe { marshal_layout_lines(lines_ptr, line_count) }) else {
        return ptr::null_mut();
    };
    let blank = unsafe { slice_bytes(explicit_blank, blank_len) }.unwrap_or(&[]);
    let want_map = !out_map.is_null() && map_cap >= line_count;
    let (merged, map) = smart_merge_paragraphs_with_layout_u16(&lines, blank, want_map);
    if want_map {
        let dst = unsafe { slice::from_raw_parts_mut(out_map, line_count) };
        dst.copy_from_slice(&map);
    }
    leak_boxed_u16(merged, out_len)
}

#[no_mangle]
pub unsafe extern "C" fn fka_ocr_format_layout_u16(
    lines_ptr: *const FkaOcrLayoutLineInput,
    line_count: usize,
    mode: i32,
    explicit_blank: *const u8,
    blank_len: usize,
    out_map: *mut i32,
    map_cap: usize,
    out_len: *mut usize,
) -> *mut u16 {
    if !out_len.is_null() {
        unsafe { *out_len = 0; }
    }
    let Some(lines) = (unsafe { marshal_layout_lines(lines_ptr, line_count) }) else {
        return ptr::null_mut();
    };
    let blank = unsafe { slice_bytes(explicit_blank, blank_len) }.unwrap_or(&[]);
    let want_map = !out_map.is_null() && map_cap >= line_count;
    let (merged, map) = format_layout_for_line_break_mode_u16(&lines, mode, blank, want_map);
    if want_map {
        let dst = unsafe { slice::from_raw_parts_mut(out_map, line_count) };
        dst.copy_from_slice(&map);
    }
    leak_boxed_u16(merged, out_len)
}

// ── BrowserBookmarkIndex ─────────────────────────────────────────────────────

#[repr(C)]
#[derive(Clone, Copy)]
pub struct FkaBmSlice {
    pub ptr: *const c_char,
    pub len: usize,
}

#[repr(C)]
pub struct FkaBookmarkScoreInput {
    pub title_lower: FkaBmSlice,
    pub title_acronym_lower: FkaBmSlice,
    pub host_lower: FkaBmSlice,
    pub url_lower: FkaBmSlice,
    pub folder_lower: FkaBmSlice,
    pub folder_acronym_lower: FkaBmSlice,
    pub words_offset: usize,
    pub words_count: usize,
    pub date_added_micros: u64,
}

unsafe fn bm_slice<'a>(s: FkaBmSlice) -> &'a [u8] {
    unsafe { slice_bytes(s.ptr as *const u8, s.len) }.unwrap_or(&[])
}

#[no_mangle]
pub unsafe extern "C" fn fka_bm_is_safe_http_url(url: *const c_char, len: usize) -> i32 {
    let Some(bytes) = (unsafe { slice_bytes(url as *const u8, len) }) else {
        return 0;
    };
    if is_safe_http_url(bytes) { 1 } else { 0 }
}

#[no_mangle]
pub unsafe extern "C" fn fka_bm_extract_host_lower(
    url_lower: *const c_char,
    len: usize,
    out_len: *mut usize,
) -> *mut c_char {
    let Some(bytes) = (unsafe { slice_bytes(url_lower as *const u8, len) }) else {
        if !out_len.is_null() { unsafe { *out_len = 0 }; }
        return ptr::null_mut();
    };
    leak_boxed_bytes(extract_host_lower_from_lower_url(bytes), out_len) as *mut c_char
}

#[no_mangle]
pub unsafe extern "C" fn fka_bm_extract_origin_lower(
    url: *const c_char,
    len: usize,
    out_len: *mut usize,
) -> *mut c_char {
    let Some(bytes) = (unsafe { slice_bytes(url as *const u8, len) }) else {
        if !out_len.is_null() { unsafe { *out_len = 0 }; }
        return ptr::null_mut();
    };
    leak_boxed_bytes(extract_origin_lower(bytes), out_len) as *mut c_char
}

#[no_mangle]
pub unsafe extern "C" fn fka_bm_build_origin_prefixes_nul(
    origin_lower: *const c_char,
    len: usize,
    out_len: *mut usize,
) -> *mut c_char {
    let Some(bytes) = (unsafe { slice_bytes(origin_lower as *const u8, len) }) else {
        if !out_len.is_null() { unsafe { *out_len = 0 }; }
        return ptr::null_mut();
    };
    let prefixes = build_origin_fallback_prefixes(bytes);
    let mut packed = Vec::new();
    for (idx, p) in prefixes.iter().enumerate() {
        if idx > 0 {
            packed.push(0u8);
        }
        packed.extend_from_slice(p);
    }
    leak_boxed_bytes(packed, out_len) as *mut c_char
}

#[no_mangle]
pub unsafe extern "C" fn fka_bm_detect_image_mime(data: *const u8, len: usize) -> *const c_char {
    let Some(bytes) = (unsafe { slice_bytes(data, len) }) else {
        return ptr::null();
    };
    match detect_image_mime_cstr(bytes) {
        Some(m) => m.as_ptr() as *const c_char,
        None => ptr::null(),
    }
}

#[no_mangle]
pub unsafe extern "C" fn fka_bm_build_sqlite_file_uri(
    utf8_path: *const c_char,
    path_len: usize,
    query_flags: *const c_char,
    flags_len: usize,
    out_len: *mut usize,
) -> *mut c_char {
    let Some(path_bytes) = (unsafe { slice_bytes(utf8_path as *const u8, path_len) }) else {
        if !out_len.is_null() { unsafe { *out_len = 0 }; }
        return ptr::null_mut();
    };
    let flags_bytes = unsafe { slice_bytes(query_flags as *const u8, flags_len) }.unwrap_or(&[]);
    leak_boxed_bytes(build_sqlite_file_uri(path_bytes, flags_bytes), out_len) as *mut c_char
}

#[no_mangle]
pub unsafe extern "C" fn fka_bm_should_skip_profile(lower_dir: *const c_char, len: usize) -> i32 {
    let Some(bytes) = (unsafe { slice_bytes(lower_dir as *const u8, len) }) else {
        return 1;
    };
    if should_skip_chromium_profile_subdir(bytes) { 1 } else { 0 }
}

#[no_mangle]
pub unsafe extern "C" fn fka_bm_parse_query(
    raw_query: *const c_char,
    len: usize,
    out_is_explicit: *mut i32,
    out_len: *mut usize,
) -> *mut c_char {
    if !out_is_explicit.is_null() {
        unsafe { *out_is_explicit = 0; }
    }
    let Some(bytes) = (unsafe { slice_bytes(raw_query as *const u8, len) }) else {
        if !out_len.is_null() { unsafe { *out_len = 0 }; }
        return ptr::null_mut();
    };
    let (is_explicit, clean) = parse_bookmark_query(bytes);
    if !out_is_explicit.is_null() {
        unsafe { *out_is_explicit = if is_explicit { 1 } else { 0 }; }
    }
    leak_boxed_bytes(clean, out_len) as *mut c_char
}

#[no_mangle]
pub unsafe extern "C" fn fka_bm_should_mix_general_query(raw_query: *const c_char, len: usize) -> i32 {
    let Some(bytes) = (unsafe { slice_bytes(raw_query as *const u8, len) }) else {
        return 0;
    };
    if should_mix_bookmarks_in_general_query(bytes) { 1 } else { 0 }
}

#[no_mangle]
pub unsafe extern "C" fn fka_bm_free_hits(ptr: *mut BookmarkScoreHit, len: usize) {
    if ptr.is_null() || len == 0 {
        return;
    }
    unsafe {
        let _ = Box::from_raw(slice::from_raw_parts_mut(ptr, len));
    }
}

#[no_mangle]
pub unsafe extern "C" fn fka_bm_score_entries(
    entries_ptr: *const FkaBookmarkScoreInput,
    entry_count: usize,
    words_ptr: *const FkaBmSlice,
    total_word_count: usize,
    query: *const c_char,
    query_len: usize,
    limit: usize,
    min_score: i32,
    out_hit_count: *mut usize,
) -> *mut BookmarkScoreHit {
    if !out_hit_count.is_null() {
        unsafe { *out_hit_count = 0; }
    }
    if entries_ptr.is_null()
        || entry_count == 0
        || entry_count > MAX_BOOKMARK_ENTRIES
        || total_word_count > MAX_BOOKMARK_WORDS_TOTAL
        || (total_word_count > 0 && words_ptr.is_null())
    {
        return ptr::null_mut();
    }
    let Some(query_bytes) = (unsafe { slice_bytes(query as *const u8, query_len) }) else {
        return ptr::null_mut();
    };
    let raw_entries = unsafe { slice::from_raw_parts(entries_ptr, entry_count) };
    let mut word_slices: Vec<&[u8]> = Vec::with_capacity(total_word_count);
    if total_word_count > 0 {
        let raw_words = unsafe { slice::from_raw_parts(words_ptr, total_word_count) };
        for &w in raw_words {
            word_slices.push(unsafe { bm_slice(w) });
        }
    }
    let mut views: Vec<BookmarkScoreView<'_>> = Vec::with_capacity(entry_count);
    for e in raw_entries {
        let words = if e.words_count == 0 {
            &[][..]
        } else if let Some(end) = e.words_offset.checked_add(e.words_count) {
            if end <= word_slices.len() {
                &word_slices[e.words_offset..end]
            } else {
                &[][..]
            }
        } else {
            &[][..]
        };
        views.push(BookmarkScoreView {
            title_lower: unsafe { bm_slice(e.title_lower) },
            title_acronym_lower: unsafe { bm_slice(e.title_acronym_lower) },
            title_words_lower: words,
            host_lower: unsafe { bm_slice(e.host_lower) },
            url_lower: unsafe { bm_slice(e.url_lower) },
            folder_lower: unsafe { bm_slice(e.folder_lower) },
            folder_acronym_lower: unsafe { bm_slice(e.folder_acronym_lower) },
            date_added_micros: e.date_added_micros,
        });
    }
    let hits = score_and_rank_bookmarks(&views, query_bytes, limit, min_score);
    let boxed = hits.into_boxed_slice();
    let len = boxed.len();
    if !out_hit_count.is_null() {
        unsafe { *out_hit_count = len; }
    }
    if len == 0 {
        return ptr::null_mut();
    }
    Box::into_raw(boxed) as *mut BookmarkScoreHit
}

// ── SearchExpression (cold-path parser) ──────────────────────────────────────

#[no_mangle]
pub unsafe extern "C" fn fka_se_find_fw_colon_u16(token: *const u16, len: usize) -> isize {
    let Some(s) = (unsafe { slice_u16(token, len) }) else {
        return -1;
    };
    match find_fullwidth_operator_colon_u16(s) {
        Some(pos) => pos as isize,
        None => -1,
    }
}

#[no_mangle]
pub unsafe extern "C" fn fka_se_match_category_macro_u16(
    token: *const u16,
    len: usize,
    out_prefix_len: *mut usize,
) -> i32 {
    if !out_prefix_len.is_null() {
        unsafe { *out_prefix_len = 0; }
    }
    let Some(s) = (unsafe { slice_u16(token, len) }) else {
        return -1;
    };
    match match_category_macro_u16(s) {
        Some((id, plen)) => {
            if !out_prefix_len.is_null() {
                unsafe { *out_prefix_len = plen; }
            }
            id
        }
        None => -1,
    }
}

#[no_mangle]
pub unsafe extern "C" fn fka_se_macro_extensions_nul(
    macro_id: i32,
    out_len: *mut usize,
) -> *const c_char {
    match macro_extensions_nul(macro_id) {
        Some(bytes) => {
            if !out_len.is_null() {
                unsafe { *out_len = bytes.len(); }
            }
            bytes.as_ptr() as *const c_char
        }
        None => {
            if !out_len.is_null() {
                unsafe { *out_len = 0; }
            }
            ptr::null()
        }
    }
}

#[no_mangle]
pub unsafe extern "C" fn fka_se_free_tokens(ptr: *mut TokenSpan, len: usize) {
    if ptr.is_null() || len == 0 {
        return;
    }
    unsafe {
        let _ = Box::from_raw(slice::from_raw_parts_mut(ptr, len));
    }
}

#[no_mangle]
pub unsafe extern "C" fn fka_se_tokenize_query_u16(
    query: *const u16,
    len: usize,
    out_text_buf: *mut *mut u16,
    out_text_len: *mut usize,
    out_tokens: *mut *mut TokenSpan,
    out_token_count: *mut usize,
) -> i32 {
    unsafe {
        if !out_text_buf.is_null() { *out_text_buf = ptr::null_mut(); }
        if !out_text_len.is_null() { *out_text_len = 0; }
        if !out_tokens.is_null() { *out_tokens = ptr::null_mut(); }
        if !out_token_count.is_null() { *out_token_count = 0; }
    }
    let Some(q) = (unsafe { slice_u16(query, len) }) else {
        return 0;
    };
    if q.is_empty() {
        return 1;
    }
    let tok = tokenize_and_expand_query_u16(q);
    if !out_text_buf.is_null() {
        let tptr = leak_boxed_u16(tok.text_buf, out_text_len);
        unsafe { *out_text_buf = tptr; }
    }
    if !out_tokens.is_null() {
        let boxed = tok.spans.into_boxed_slice();
        let sc = boxed.len();
        if !out_token_count.is_null() {
            unsafe { *out_token_count = sc; }
        }
        if sc > 0 {
            unsafe { *out_tokens = Box::into_raw(boxed) as *mut TokenSpan; }
        }
    }
    1
}

#[no_mangle]
pub extern "C" fn fka_se_days_in_month(year: i32, month: i32) -> i32 {
    days_in_month(year, month)
}

#[no_mangle]
pub unsafe extern "C" fn fka_se_parse_date_modifier_u16(
    spec: *const u16,
    len: usize,
) -> ParsedDateModifier {
    let Some(s) = (unsafe { slice_u16(spec, len) }) else {
        return ParsedDateModifier::default();
    };
    parse_date_modifier_u16(s)
}

#[no_mangle]
pub unsafe extern "C" fn fka_se_parse_size_clause_u16(
    spec: *const u16,
    len: usize,
) -> ParsedSizeClause {
    let Some(s) = (unsafe { slice_u16(spec, len) }) else {
        return ParsedSizeClause::default();
    };
    parse_size_clause_u16(s)
}

// ── DeepOcrEngine (non-OpenCV helpers) ───────────────────────────────────────

#[no_mangle]
pub unsafe extern "C" fn fka_deep_ocr_free_ctc_spans(ptr: *mut CtcSpan, len: usize) {
    if ptr.is_null() || len == 0 {
        return;
    }
    unsafe {
        let _ = Box::from_raw(slice::from_raw_parts_mut(ptr, len));
    }
}

#[no_mangle]
pub unsafe extern "C" fn fka_deep_ocr_ctc_decode_spans(
    data: *const f32,
    rows: usize,
    cols: usize,
    valid_width_ratio: f32,
    out_valid_steps: *mut f32,
    out_span_count: *mut usize,
) -> *mut CtcSpan {
    if !out_valid_steps.is_null() {
        unsafe { *out_valid_steps = 1.0; }
    }
    if !out_span_count.is_null() {
        unsafe { *out_span_count = 0; }
    }
    if data.is_null() || rows == 0 || cols <= 1 {
        return ptr::null_mut();
    }
    let Some(total) = rows.checked_mul(cols) else {
        return ptr::null_mut();
    };
    if total > MAX_CTC_ELEMS {
        return ptr::null_mut();
    }
    let mat_slice = unsafe { slice::from_raw_parts(data, total) };
    let (spans, valid_steps) = decode_ctc_greedy_spans(mat_slice, rows, cols, valid_width_ratio);
    if !out_valid_steps.is_null() {
        unsafe { *out_valid_steps = valid_steps; }
    }
    let boxed = spans.into_boxed_slice();
    let len = boxed.len();
    if !out_span_count.is_null() {
        unsafe { *out_span_count = len; }
    }
    if len == 0 {
        return ptr::null_mut();
    }
    Box::into_raw(boxed) as *mut CtcSpan
}

#[no_mangle]
pub unsafe extern "C" fn fka_deep_ocr_ctc_compute_intervals(
    spans_ptr: *mut CtcSpan,
    count: usize,
    valid_steps: f32,
) {
    if spans_ptr.is_null() || count == 0 || count > MAX_CTC_SPANS {
        return;
    }
    let spans = unsafe { slice::from_raw_parts_mut(spans_ptr, count) };
    compute_ctc_char_intervals(spans, valid_steps);
}

#[no_mangle]
pub unsafe extern "C" fn fka_deep_ocr_normalize_json_punct(
    utf8: *const c_char,
    len: usize,
    out_changed: *mut i32,
    out_len: *mut usize,
) -> *mut c_char {
    if !out_changed.is_null() {
        unsafe { *out_changed = 0; }
    }
    if !out_len.is_null() {
        unsafe { *out_len = 0; }
    }
    let Some(bytes) = (unsafe { slice_bytes(utf8 as *const u8, len) }) else {
        return ptr::null_mut();
    };
    let Ok(s) = core::str::from_utf8(bytes) else {
        return ptr::null_mut();
    };
    match normalize_structured_json_punctuation(s) {
        Some(rebuilt) => {
            if !out_changed.is_null() {
                unsafe { *out_changed = 1; }
            }
            leak_boxed_bytes(rebuilt.into_bytes(), out_len) as *mut c_char
        }
        None => ptr::null_mut(),
    }
}

// ── GestureRecognizer ────────────────────────────────────────────────────────

#[no_mangle]
pub extern "C" fn fka_ges_clamp_dpi(dpi_scale: f64) -> f64 {
    clamp_dpi_scale(dpi_scale)
}

#[no_mangle]
pub extern "C" fn fka_ges_scaled_min_seg_px(min_seg_dp: i32, dpi_scale: f64) -> f64 {
    compute_scaled_min_segment_px(min_seg_dp, dpi_scale)
}

#[no_mangle]
pub extern "C" fn fka_ges_angle_to_dir(
    angle_rad: f64,
    angle_tol_deg: f64,
    active_diag_mask: u8,
) -> u8 {
    angle_rad_to_dir(angle_rad, angle_tol_deg, active_diag_mask)
}

#[no_mangle]
pub extern "C" fn fka_ges_is_advancing(
    dir: u8,
    peak_x: i32,
    peak_y: i32,
    cur_x: i32,
    cur_y: i32,
    angle_tol_deg: f64,
    active_diag_mask: u8,
) -> i32 {
    if is_advancing(dir, peak_x, peak_y, cur_x, cur_y, angle_tol_deg, active_diag_mask) {
        1
    } else {
        0
    }
}

#[no_mangle]
pub extern "C" fn fka_ges_is_adjacent_45(a: u8, b: u8) -> i32 {
    if is_adjacent_45(a, b) { 1 } else { 0 }
}

#[no_mangle]
pub unsafe extern "C" fn fka_ges_free_segments(ptr: *mut DirectionSegment, count: usize) {
    if ptr.is_null() || count == 0 {
        return;
    }
    unsafe {
        let _ = Box::from_raw(slice::from_raw_parts_mut(ptr, count));
    }
}

#[no_mangle]
pub unsafe extern "C" fn fka_ges_simplify_segments(
    segs_ptr: *const DirectionSegment,
    seg_count: usize,
    pts_ptr: *const TrackPoint,
    pt_count: usize,
    dpi_scale: f64,
    angle_tol_deg: f64,
    active_diag_mask: u8,
    out_count: *mut usize,
) -> *mut DirectionSegment {
    if !out_count.is_null() {
        unsafe { *out_count = 0 };
    }
    if segs_ptr.is_null() || seg_count == 0 || seg_count > 65_536 {
        return ptr::null_mut();
    }
    let segs = unsafe { slice::from_raw_parts(segs_ptr, seg_count) }.to_vec();
    let pts = if !pts_ptr.is_null() && pt_count > 0 && pt_count <= 65_536 {
        Some(unsafe { slice::from_raw_parts(pts_ptr, pt_count) })
    } else {
        None
    };
    let out = simplify_segments_detailed(segs, pts, dpi_scale, angle_tol_deg, active_diag_mask);
    let boxed = out.into_boxed_slice();
    let len = boxed.len();
    if !out_count.is_null() {
        unsafe { *out_count = len };
    }
    if len == 0 {
        ptr::null_mut()
    } else {
        Box::into_raw(boxed) as *mut DirectionSegment
    }
}

#[no_mangle]
pub unsafe extern "C" fn fka_ges_refine_code(
    code_ptr: *const c_char,
    code_len: usize,
    pts_ptr: *const TrackPoint,
    pt_count: usize,
    min_seg_dist: i32,
    dpi_scale: f64,
    active_diag_mask: u8,
    out_len: *mut usize,
) -> *mut c_char {
    let Some(bytes) = (unsafe { slice_bytes(code_ptr as *const u8, code_len) }) else {
        if !out_len.is_null() { unsafe { *out_len = 0 }; }
        return ptr::null_mut();
    };
    let code = core::str::from_utf8(bytes).unwrap_or("");
    let pts = if !pts_ptr.is_null() && pt_count > 0 && pt_count <= 65_536 {
        unsafe { slice::from_raw_parts(pts_ptr, pt_count) }
    } else {
        &[]
    };
    let refined = refine_code_with_path(code, pts, min_seg_dist, dpi_scale, active_diag_mask);
    leak_boxed_bytes(refined.into_bytes(), out_len) as *mut c_char
}

#[no_mangle]
pub unsafe extern "C" fn fka_ges_is_scribble_canceled(
    dirs_ptr: *const u8,
    dir_count: usize,
    pts_ptr: *const TrackPoint,
    pt_count: usize,
    dpi_scale: f64,
) -> i32 {
    if pts_ptr.is_null() || pt_count == 0 || pt_count > 65_536 {
        return 0;
    }
    let dirs = if !dirs_ptr.is_null() && dir_count > 0 && dir_count <= 65_536 {
        unsafe { slice::from_raw_parts(dirs_ptr, dir_count) }
    } else {
        &[]
    };
    let pts = unsafe { slice::from_raw_parts(pts_ptr, pt_count) };
    if is_scribble_canceled(dirs, pts, dpi_scale) { 1 } else { 0 }
}

#[no_mangle]
pub unsafe extern "C" fn fka_ges_compile_shape_template(
    bare_ptr: *const c_char,
    bare_len: usize,
    out_info: *mut CompiledTemplateInfo,
) -> i32 {
    if out_info.is_null() {
        return 0;
    }
    let Some(bytes) = (unsafe { slice_bytes(bare_ptr as *const u8, bare_len) }) else {
        return 0;
    };
    let bare = core::str::from_utf8(bytes).unwrap_or("");
    let info = compile_single_shape_template(bare);
    unsafe { *out_info = info };
    if info.segment_count > 0 && info.prototype_count > 0 { 1 } else { 0 }
}

#[no_mangle]
pub unsafe extern "C" fn fka_ges_compute_shape_similarity(
    pts_ptr: *const TrackPoint,
    pt_count: usize,
    bare_ptr: *const c_char,
    bare_len: usize,
) -> i32 {
    if pts_ptr.is_null() || pt_count < 2 || pt_count > 65_536 {
        return 0;
    }
    let Some(bytes) = (unsafe { slice_bytes(bare_ptr as *const u8, bare_len) }) else {
        return 0;
    };
    let bare = core::str::from_utf8(bytes).unwrap_or("");
    let pts = unsafe { slice::from_raw_parts(pts_ptr, pt_count) };
    compute_shape_similarity(pts, bare)
}

#[no_mangle]
pub unsafe extern "C" fn fka_ges_match_compiled_shapes(
    pts_ptr: *const TrackPoint,
    pt_count: usize,
    infos_ptr: *const CompiledTemplateInfo,
    bare_ptrs: *const *const c_char,
    bare_lens: *const usize,
    count: usize,
    threshold_percent: i32,
    min_seg_dist: i32,
    dpi_scale: f64,
    out_diag: *mut ShapeMatchDiag,
) -> i32 {
    if !out_diag.is_null() {
        unsafe { *out_diag = ShapeMatchDiag::default() };
    }
    if pts_ptr.is_null()
        || pt_count < 2
        || pt_count > 65_536
        || infos_ptr.is_null()
        || bare_ptrs.is_null()
        || bare_lens.is_null()
        || count == 0
        || count > 4096
    {
        return 0;
    }
    let pts = unsafe { slice::from_raw_parts(pts_ptr, pt_count) };
    let infos = unsafe { slice::from_raw_parts(infos_ptr, count) };
    let mut bare_strs: Vec<&str> = Vec::with_capacity(count);
    for i in 0..count {
        let bp = unsafe { *bare_ptrs.add(i) };
        let bl = unsafe { *bare_lens.add(i) };
        let bs = unsafe { slice_bytes(bp as *const u8, bl) }.unwrap_or(&[]);
        bare_strs.push(core::str::from_utf8(bs).unwrap_or(""));
    }
    let (matched, diag) = match_compiled_shapes(pts, infos, &bare_strs, threshold_percent, min_seg_dist, dpi_scale);
    if !out_diag.is_null() {
        unsafe { *out_diag = diag };
    }
    if matched { 1 } else { 0 }
}
