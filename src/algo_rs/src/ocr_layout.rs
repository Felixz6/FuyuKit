#![forbid(unsafe_code)]
//! Pure Rust OCR soft-wrap seamless joining and 2D/text dual-track paragraph merge engine.
//!
//! Replaces `OcrParagraphMergePolicy.cpp`, `OcrEngine::shouldSeamlessJoinSoftWrappedJsonLine`,
//! and `OcrEngine::normalizeLineBreakMode` with zero external dependencies and zero `unsafe`.

use std::collections::BTreeMap;

pub const LINE_BREAK_MODE_PRESERVE: i32 = 0;
pub const LINE_BREAK_MODE_SMART_MERGE: i32 = 1;
pub const LINE_BREAK_MODE_SINGLE_LINE: i32 = 2;

/// Axis-aligned rectangle matching `cv::Rect` fields.
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub struct OcrRect {
    pub x: i32,
    pub y: i32,
    pub w: i32,
    pub h: i32,
}

impl OcrRect {
    #[inline]
    pub fn is_valid(self) -> bool {
        self.w > 0 && self.h > 0
    }
}

/// Layout line input (UTF-8 text + 2D box + region ID).
#[derive(Clone, Debug)]
pub struct OcrLayoutLine<'a> {
    pub text: &'a [u8],
    pub box_rect: OcrRect,
    pub layout_region_id: i32,
}

/// Normalizes `/ocr/lineBreakMode` string to integer mode constant.
pub fn normalize_line_break_mode(raw: &[u8]) -> i32 {
    if raw == b"smart_merge" {
        LINE_BREAK_MODE_SMART_MERGE
    } else if raw == b"single_line" {
        LINE_BREAK_MODE_SINGLE_LINE
    } else {
        LINE_BREAK_MODE_PRESERVE
    }
}

#[inline]
fn is_json_key_start(s: &[u8], start: usize) -> bool {
    if start >= s.len() || s[start] != b'"' {
        return false;
    }
    let mut j = start + 1;
    let mut key_len = 0usize;
    while j < s.len() && s[j] != b'"' && s[j] != b'\r' && s[j] != b'\n' {
        if s[j] < 0x20 {
            return false;
        }
        j += 1;
        key_len += 1;
        if key_len > 96 {
            return false;
        }
    }
    if key_len == 0 || j >= s.len() || s[j] != b'"' {
        return false;
    }
    let mut k = j + 1;
    while k < s.len() && (s[k] == b' ' || s[k] == b'\t') {
        k += 1;
    }
    k < s.len() && s[k] == b':'
}

#[inline]
fn starts_with_ascii_ci(s: &[u8], prefix: &[u8]) -> bool {
    if s.len() < prefix.len() {
        return false;
    }
    for i in 0..prefix.len() {
        if s[i].to_ascii_lowercase() != prefix[i].to_ascii_lowercase() {
            return false;
        }
    }
    true
}

#[inline]
fn is_url_byte(c: u8) -> bool {
    c.is_ascii_alphanumeric()
        || matches!(
            c,
            b'/' | b':' | b'.' | b'-' | b'_' | b'?' | b'&' | b'=' | b'%' | b'#' | b'~'
                | b'+' | b'@' | b'!' | b'$' | b',' | b';' | b'(' | b')'
        )
}

#[derive(Clone, Copy, Debug, Default)]
struct JsonQuoteState {
    in_string: bool,
    escaped: bool,
    has_json_context: bool,
    last_open_after_json_punct: bool,
    last_non_space_outside: u8,
}

impl JsonQuoteState {
    /// Feeds bytes starting at `offset` within `full_buf` (needed so `is_json_key_start`
    /// can look ahead across `full_buf` when a `"` opens outside a string).
    fn feed_slice(&mut self, full_buf: &[u8], offset: usize) {
        let mut i = offset;
        while i < full_buf.len() {
            let ch = full_buf[i];
            if self.in_string {
                if self.escaped {
                    self.escaped = false;
                } else if ch == b'\\' {
                    self.escaped = true;
                } else if ch == b'"' {
                    self.in_string = false;
                    self.last_non_space_outside = b'"';
                }
                i += 1;
                continue;
            }

            if ch == b'"' {
                if !self.has_json_context && is_json_key_start(full_buf, i) {
                    self.has_json_context = true;
                }
                self.last_open_after_json_punct = matches!(
                    self.last_non_space_outside,
                    b':' | b',' | b'[' | b'{'
                );
                self.in_string = true;
                self.escaped = false;
                i += 1;
                continue;
            }

            if ch == b':' && self.last_non_space_outside == b'"' {
                self.has_json_context = true;
            }
            if !matches!(ch, b' ' | b'\t' | b'\r' | b'\n') {
                self.last_non_space_outside = ch;
            }
            i += 1;
        }
    }

    fn scan(buf: &[u8]) -> Self {
        let mut st = Self::default();
        st.feed_slice(buf, 0);
        st
    }
}

fn should_seamless_join_with_state(
    accumulated: &[u8],
    quote_state: &JsonQuoteState,
    next_line: &[u8],
    prev_box: Option<OcrRect>,
    next_box: Option<OcrRect>,
) -> bool {
    if accumulated.is_empty() || next_line.is_empty() {
        return false;
    }

    // 1. Physical same-column adjacency check (using i64 to avoid overflow on malformed coords).
    if let (Some(pb), Some(nb)) = (prev_box, next_box) {
        if pb.is_valid() && nb.is_valid() {
            let max_h = (pb.h as i64).max(nb.h as i64);
            if (nb.y as i64) < (pb.y as i64) - max_h / 2 {
                return false;
            }
            let vertical_gap = (nb.y as i64) - ((pb.y as i64) + (pb.h as i64));
            let max_gap = 22i64.max((max_h as f32 * 2.4f32).round() as i64);
            if vertical_gap > max_gap {
                return false;
            }
            let p_right = (pb.x as i64) + (pb.w as i64);
            let n_right = (nb.x as i64) + (nb.w as i64);
            let h_overlap = p_right.min(n_right) - (pb.x as i64).max(nb.x as i64);
            if h_overlap <= 0 {
                return false;
            }
        }
    }

    // 2. Unclosed JSON string continuation with guard against OCR dropping closing quote before next key.
    if quote_state.in_string
        && (quote_state.has_json_context || quote_state.last_open_after_json_punct)
    {
        let mut next_start = 0usize;
        while next_start < next_line.len()
            && (next_line[next_start] == b' ' || next_line[next_start] == b'\t')
        {
            next_start += 1;
        }
        return next_start < next_line.len() && !is_json_key_start(next_line, next_start);
    }

    // 3. Long URL and Windows local/UNC path soft-wrap continuation.
    let last_nl = accumulated.iter().rposition(|&b| b == b'\r' || b == b'\n');
    let mut prev_line = match last_nl {
        Some(idx) => &accumulated[idx + 1..],
        None => accumulated,
    };
    while let Some(&b) = prev_line.last() {
        if b == b' ' || b == b'\t' {
            prev_line = &prev_line[..prev_line.len() - 1];
        } else {
            break;
        }
    }

    let mut next_trim = next_line;
    while let Some(&b) = next_trim.first() {
        if b == b' ' || b == b'\t' {
            next_trim = &next_trim[1..];
        } else {
            break;
        }
    }
    while let Some(&b) = next_trim.last() {
        if b == b' ' || b == b'\t' {
            next_trim = &next_trim[..next_trim.len() - 1];
        } else {
            break;
        }
    }
    if prev_line.is_empty() || next_trim.is_empty() || next_trim.contains(&b'\t') {
        return false;
    }

    let prev_tail_token = match prev_line.iter().rposition(|&b| b == b' ' || b == b'\t') {
        Some(idx) => &prev_line[idx + 1..],
        None => prev_line,
    };
    if prev_tail_token.is_empty() {
        return false;
    }

    // 3a. Long URL continuation (never glue two independent URLs together).
    let prev_is_url = starts_with_ascii_ci(prev_tail_token, b"https://")
        || starts_with_ascii_ci(prev_tail_token, b"http://");
    let next_starts_new_url = starts_with_ascii_ci(next_trim, b"https://")
        || starts_with_ascii_ci(next_trim, b"http://");
    if prev_is_url && !next_starts_new_url && !next_trim.contains(&b' ') {
        let mut all_url_chars = true;
        let mut next_has_url_punct = false;
        for &uc in next_trim {
            if !is_url_byte(uc) {
                all_url_chars = false;
                break;
            }
            if matches!(uc, b'/' | b'?' | b'&' | b'=' | b'%' | b'#' | b'.') {
                next_has_url_punct = true;
            }
        }
        let tail_ch = prev_tail_token[prev_tail_token.len() - 1];
        let prev_ends_with_url_delim =
            matches!(tail_ch, b'/' | b'?' | b'&' | b'=' | b'%' | b'#' | b'-' | b'_');
        if all_url_chars
            && (prev_ends_with_url_delim || (prev_tail_token.len() >= 28 && next_has_url_punct))
        {
            return true;
        }
    }

    // 3b. Windows local or UNC path soft-wrapped right after `\`.
    let prev_is_win_path = (prev_tail_token.len() >= 4
        && prev_tail_token[0].is_ascii_alphabetic()
        && prev_tail_token[1] == b':'
        && prev_tail_token[2] == b'\\')
        || (prev_tail_token.len() >= 4 && prev_tail_token[0] == b'\\' && prev_tail_token[1] == b'\\');
    let next_starts_new_win_path = (next_trim.len() >= 3
        && next_trim[0].is_ascii_alphabetic()
        && next_trim[1] == b':'
        && next_trim[2] == b'\\')
        || (next_trim.len() >= 2 && next_trim[0] == b'\\' && next_trim[1] == b'\\');
    if prev_is_win_path
        && prev_tail_token[prev_tail_token.len() - 1] == b'\\'
        && !next_starts_new_win_path
        && !next_starts_new_url
        && next_trim[0] != b'\\'
        && next_trim[0] != b'"'
    {
        return true;
    }

    false
}

/// Public entry matching `OcrEngine::shouldSeamlessJoinSoftWrappedJsonLine`.
pub fn should_seamless_join_soft_wrapped_json_line(
    accumulated: &[u8],
    next_line: &[u8],
    prev_box: Option<OcrRect>,
    next_box: Option<OcrRect>,
) -> bool {
    if accumulated.is_empty() || next_line.is_empty() {
        return false;
    }
    let st = JsonQuoteState::scan(accumulated);
    should_seamless_join_with_state(accumulated, &st, next_line, prev_box, next_box)
}

#[inline]
fn is_cjk_or_fullwidth_u16(ch: u16) -> bool {
    (0x3400..=0x4DBF).contains(&ch)
        || (0x4E00..=0x9FFF).contains(&ch)
        || (0x2E80..=0x2FDF).contains(&ch)
        || (0x3000..=0x33FF).contains(&ch)
        || (0xAC00..=0xD7AF).contains(&ch)
        || (0xF900..=0xFAFF).contains(&ch)
        || (0xFE10..=0xFE6F).contains(&ch)
        || (0xFF00..=0xFFEF).contains(&ch)
        || (0xD840..=0xD884).contains(&ch)
        || (0xDC00..=0xDFFF).contains(&ch)
}

#[inline]
fn is_ascii_alpha_u16(ch: u16) -> bool {
    (ch >= b'a' as u16 && ch <= b'z' as u16) || (ch >= b'A' as u16 && ch <= b'Z' as u16)
}

#[inline]
fn is_ascii_digit_u16(ch: u16) -> bool {
    ch >= b'0' as u16 && ch <= b'9' as u16
}

#[inline]
fn is_sentence_terminal_punct_u16(ch: u16) -> bool {
    matches!(
        ch,
        0x3002 // 。
            | 0xFF01 // ！
            | 0xFF1F // ？
            | 0xFF1B // ；
            | 0xFF1A // ：
            | 0x002E // .
            | 0x0021 // !
            | 0x003F // ?
            | 0x003B // ;
            | 0x003A // :
    )
}

fn looks_like_list_or_heading_text_u16(trimmed: &[u16]) -> bool {
    let Some(&c0) = trimmed.first() else {
        return false;
    };
    if matches!(
        c0,
        0x0023 // #
            | 0x2022 // •
            | 0x00B7 // ·
            | 0x25CF // ●
            | 0x25CB // ○
            | 0x25AA // ▪
            | 0x25AB // ▫
            | 0x2014 // —
    ) {
        return true;
    }
    if (c0 == b'-' as u16 || c0 == b'*' as u16 || c0 == b'+' as u16)
        && trimmed.len() >= 2
        && trimmed[1] == b' ' as u16
    {
        return true;
    }
    let mut idx = 0usize;
    if c0 == b'(' as u16 || c0 == 0xFF08 || c0 == b'[' as u16 {
        idx += 1;
    }
    let mut digits = 0usize;
    while idx < trimmed.len() && is_ascii_digit_u16(trimmed[idx]) && digits < 4 {
        idx += 1;
        digits += 1;
    }
    if digits > 0 && idx < trimmed.len() {
        let sep = trimmed[idx];
        if matches!(
            sep,
            0x002E // .
                | 0x0029 // )
                | 0xFF09 // ）
                | 0x005D // ]
                | 0x3001 // 、
        ) && (idx + 1 >= trimmed.len()
            || trimmed[idx + 1] == b' ' as u16
            || is_cjk_or_fullwidth_u16(trimmed[idx + 1]))
        {
            return true;
        }
    }
    false
}

#[inline]
fn is_ocr_trim_ws_u16(ch: u16) -> bool {
    ch == b' ' as u16 || ch == b'\t' as u16 || ch == b'\r' as u16
}

fn trim_ocr_line_u16(s: &[u16]) -> &[u16] {
    let mut a = 0usize;
    while a < s.len() && is_ocr_trim_ws_u16(s[a]) {
        a += 1;
    }
    let mut b = s.len();
    while b > a && is_ocr_trim_ws_u16(s[b - 1]) {
        b -= 1;
    }
    &s[a..b]
}

#[inline]
fn utf16_to_utf8_bytes(s: &[u16]) -> Vec<u8> {
    String::from_utf16_lossy(s).into_bytes()
}

/// Maintains `out` (UTF-16), `out_utf8` (mirrored UTF-8), and `quote_state` incrementally.
/// Keeps multi-line paragraph merging O(N) while preserving exact parity with `JsonQuoteState::scan`.
struct MergeAccumulator {
    out_u16: Vec<u16>,
    out_utf8: Vec<u8>,
    quote_state: JsonQuoteState,
}

impl MergeAccumulator {
    fn with_capacity(u16_cap: usize) -> Self {
        Self {
            out_u16: Vec::with_capacity(u16_cap),
            out_utf8: Vec::with_capacity(u16_cap),
            quote_state: JsonQuoteState::default(),
        }
    }

    #[inline]
    fn is_empty(&self) -> bool {
        self.out_u16.is_empty()
    }

    #[inline]
    fn last_u16(&self) -> Option<u16> {
        self.out_u16.last().copied()
    }

    fn push_ascii_bytes(&mut self, ascii: &[u8]) {
        let off = self.out_utf8.len();
        self.out_u16.extend(ascii.iter().map(|&b| b as u16));
        self.out_utf8.extend_from_slice(ascii);
        self.quote_state.feed_slice(&self.out_utf8, off);
    }

    fn push_u16_slice(&mut self, seg: &[u16]) {
        let utf8 = utf16_to_utf8_bytes(seg);
        let off = self.out_utf8.len();
        self.out_u16.extend_from_slice(seg);
        self.out_utf8.extend_from_slice(&utf8);
        self.quote_state.feed_slice(&self.out_utf8, off);
    }

    fn should_seamless_join(
        &self,
        cur_u16: &[u16],
        prev_box: Option<OcrRect>,
        next_box: Option<OcrRect>,
    ) -> bool {
        if self.out_utf8.is_empty() || cur_u16.is_empty() {
            return false;
        }
        let cur_utf8 = utf16_to_utf8_bytes(cur_u16);
        should_seamless_join_with_state(
            &self.out_utf8,
            &self.quote_state,
            &cur_utf8,
            prev_box,
            next_box,
        )
    }

    fn append_smart_joined_segment(&mut self, cur: &[u16]) {
        let Some(&prev_last) = self.out_u16.last() else {
            self.push_u16_slice(cur);
            return;
        };
        let Some(&cur_first) = cur.first() else {
            return;
        };
        if prev_last == b'-' as u16
            && self.out_u16.len() >= 2
            && is_ascii_alpha_u16(self.out_u16[self.out_u16.len() - 2])
            && (cur_first >= b'a' as u16 && cur_first <= b'z' as u16)
        {
            self.out_u16.pop();
            self.out_utf8.pop();
            // Re-sync quote state only on rare English hyphen de-wrap.
            self.quote_state = JsonQuoteState::scan(&self.out_utf8);
        } else if !is_cjk_or_fullwidth_u16(prev_last) && !is_cjk_or_fullwidth_u16(cur_first) {
            self.push_ascii_bytes(b" ");
        }
        self.push_u16_slice(cur);
    }
}

fn percentile_value(mut values: Vec<f32>, ratio: f32) -> f32 {
    if values.is_empty() {
        return 0.0;
    }
    values.sort_by(|a, b| a.total_cmp(b));
    let clamped = ratio.clamp(0.0, 1.0);
    let idx = (clamped * (values.len() - 1) as f32).floor() as usize;
    values[idx.min(values.len() - 1)]
}

#[derive(Clone, Copy, Debug)]
struct RegionGeometryStats {
    valid_count: usize,
    body_count: usize,
    median_h: f32,
    col_left: f32,
    col_right: f32,
    col_width: f32,
    median_gap: f32,
}

impl Default for RegionGeometryStats {
    fn default() -> Self {
        Self {
            valid_count: 0,
            body_count: 0,
            median_h: 20.0,
            col_left: 0.0,
            col_right: 0.0,
            col_width: 1.0,
            median_gap: 4.0,
        }
    }
}

fn analyze_region_geometries(
    lines: &[OcrLayoutLine<'_>],
    wide_lines: &[Vec<u16>],
) -> BTreeMap<i32, RegionGeometryStats> {
    struct RegionBucket {
        indices: Vec<usize>,
        heights: Vec<f32>,
    }
    let mut buckets: BTreeMap<i32, RegionBucket> = BTreeMap::new();
    for (i, line) in lines.iter().enumerate() {
        if trim_ocr_line_u16(&wide_lines[i]).is_empty() {
            continue;
        }
        if !line.box_rect.is_valid() {
            continue;
        }
        let b = buckets.entry(line.layout_region_id).or_insert_with(|| RegionBucket {
            indices: Vec::new(),
            heights: Vec::new(),
        });
        b.indices.push(i);
        b.heights.push(line.box_rect.h as f32);
    }

    let mut stats_map = BTreeMap::new();
    for (region_id, bucket) in buckets {
        let mut st = RegionGeometryStats::default();
        st.valid_count = bucket.indices.len();
        st.median_h = 8.0_f32.max(percentile_value(bucket.heights, 0.50));

        let mut body_lefts = Vec::new();
        let mut body_rights = Vec::new();
        let mut gaps = Vec::new();
        let mut prev_body_box: Option<OcrRect> = None;

        for idx in &bucket.indices {
            let b = lines[*idx].box_rect;
            if (b.h as f32) <= st.median_h * 1.25 {
                body_lefts.push(b.x as f32);
                body_rights.push((b.x as f64 + b.w as f64) as f32);
            }
            if let Some(prev) = prev_body_box {
                let dy = ((b.y as i64) - (prev.y as i64 + prev.h as i64)) as f32;
                if dy >= -st.median_h * 0.25 && dy <= st.median_h * 2.5 {
                    gaps.push(0.0_f32.max(dy));
                }
            }
            prev_body_box = Some(b);
        }

        if body_lefts.is_empty() {
            for idx in &bucket.indices {
                let b = lines[*idx].box_rect;
                body_lefts.push(b.x as f32);
                body_rights.push((b.x as f64 + b.w as f64) as f32);
            }
        }

        st.body_count = body_lefts.len();
        st.col_left = percentile_value(body_lefts, 0.20);
        st.col_right = if body_rights.len() <= 3 {
            body_rights.iter().copied().fold(f32::NEG_INFINITY, f32::max)
        } else {
            percentile_value(body_rights, 0.90)
        };
        st.col_width = 1.0_f32.max(st.col_right - st.col_left);
        st.median_gap = if gaps.is_empty() {
            st.median_h * 0.25
        } else {
            let ratio = if gaps.len() >= 2 { 0.40 } else { 0.50 };
            percentile_value(gaps, ratio)
        };
        stats_map.insert(region_id, st);
    }
    stats_map
}

fn lines_have_usable_geometry(lines: &[OcrLayoutLine<'_>], wide_lines: &[Vec<u16>]) -> bool {
    let mut valid_boxes = 0usize;
    for (i, line) in lines.iter().enumerate() {
        if trim_ocr_line_u16(&wide_lines[i]).is_empty() {
            continue;
        }
        if line.box_rect.is_valid() {
            valid_boxes += 1;
            if valid_boxes >= 2 {
                return true;
            }
        }
    }
    false
}

/// Validates whether non-blank physical lines of `raw_text` align 1:1 with `layout_lines`.
pub fn align_raw_text_with_ocr_lines(
    raw_text: &[u8],
    layout_lines: &[&[u8]],
    mut out_explicit_blank: Option<&mut [u8]>,
) -> bool {
    if let Some(ref mut flags) = out_explicit_blank {
        for f in flags.iter_mut() {
            *f = 0;
        }
    }
    if layout_lines.is_empty() {
        return false;
    }

    let is_blank = |s: &[u8]| s.iter().all(|&b| b == b' ' || b == b'\t' || b == b'\r');
    let mut matched_idx = 0usize;
    let mut saw_blank = false;
    let mut pos = 0usize;

    while pos <= raw_text.len() {
        let nl = raw_text[pos..].iter().position(|&b| b == b'\n').map(|d| pos + d);
        let mut seg = match nl {
            Some(i) => &raw_text[pos..i],
            None => &raw_text[pos..],
        };
        if seg.last() == Some(&b'\r') {
            seg = &seg[..seg.len() - 1];
        }
        if is_blank(seg) {
            saw_blank = true;
        } else {
            while matched_idx < layout_lines.len() && is_blank(layout_lines[matched_idx]) {
                matched_idx += 1;
            }
            if matched_idx >= layout_lines.len() || layout_lines[matched_idx] != seg {
                return false;
            }
            if let Some(ref mut flags) = out_explicit_blank {
                if matched_idx < flags.len() {
                    flags[matched_idx] = if saw_blank { 1 } else { 0 };
                }
            }
            matched_idx += 1;
            saw_blank = false;
        }
        match nl {
            Some(i) => pos = i + 1,
            None => break,
        }
    }

    while matched_idx < layout_lines.len() && is_blank(layout_lines[matched_idx]) {
        matched_idx += 1;
    }
    matched_idx == layout_lines.len()
}

/// Pure text heuristic smart paragraph merge on UTF-16 input, returning `(merged_u16, line_to_paragraph)`.
pub fn smart_merge_paragraphs_text_u16(raw: &[u16], want_map: bool) -> (Vec<u16>, Vec<i32>) {
    if raw.is_empty() {
        return (Vec::new(), Vec::new());
    }

    let mut lines: Vec<&[u16]> = Vec::new();
    let mut pos = 0usize;
    while pos <= raw.len() {
        let nl = raw[pos..].iter().position(|&c| c == b'\n' as u16).map(|d| pos + d);
        let mut seg = match nl {
            Some(i) => &raw[pos..i],
            None => &raw[pos..],
        };
        if seg.last() == Some(&(b'\r' as u16)) {
            seg = &seg[..seg.len() - 1];
        }
        lines.push(seg);
        match nl {
            Some(i) => pos = i + 1,
            None => break,
        }
    }

    let mut line_map = if want_map { vec![-1i32; lines.len()] } else { Vec::new() };
    if lines.len() <= 1 {
        if want_map && raw.iter().any(|&c| !is_ocr_trim_ws_u16(c)) {
            line_map[0] = 0;
        }
        return (raw.to_vec(), line_map);
    }

    let mut max_len = 0usize;
    for ln in &lines {
        if !ln.contains(&(b'\t' as u16)) {
            max_len = max_len.max(ln.len());
        }
    }

    let mut acc = MergeAccumulator::with_capacity(raw.len());
    let mut pending_paragraph_break = false;
    let mut paragraph = -1i32;
    let mut prev_raw_len = 0usize;
    let mut prev_had_tab = false;
    let mut prev_was_heading = false;

    for (i, line) in lines.iter().enumerate() {
        let cur = trim_ocr_line_u16(line);
        if cur.is_empty() {
            pending_paragraph_break = !acc.is_empty();
            prev_raw_len = 0;
            prev_had_tab = false;
            prev_was_heading = false;
            continue;
        }

        let cur_has_tab = line.contains(&(b'\t' as u16));
        let cur_is_list = looks_like_list_or_heading_text_u16(cur);
        let leading_spaces = line.iter().position(|&c| c != b' ' as u16);
        let indented = matches!(leading_spaces, Some(n) if n >= 4) || cur[0] == 0x3000;
        let displayed = if cur_has_tab || indented { *line } else { cur };

        if acc.is_empty() || pending_paragraph_break {
            if pending_paragraph_break {
                acc.push_ascii_bytes(b"\n\n");
            }
            paragraph += 1;
            acc.push_u16_slice(displayed);
        } else if prev_had_tab || cur_has_tab || prev_was_heading {
            paragraph += 1;
            acc.push_ascii_bytes(b"\n");
            acc.push_u16_slice(displayed);
        } else {
            let prev_short_ended = acc
                .last_u16()
                .map(is_sentence_terminal_punct_u16)
                .unwrap_or(false)
                && max_len >= 16
                && prev_raw_len.saturating_mul(100) < max_len.saturating_mul(68);
            if acc.should_seamless_join(cur, None, None) {
                acc.push_u16_slice(cur);
            } else if cur_is_list || indented || prev_short_ended {
                paragraph += 1;
                acc.push_ascii_bytes(b"\n");
                acc.push_u16_slice(displayed);
            } else {
                acc.append_smart_joined_segment(cur);
            }
        }

        if want_map {
            line_map[i] = paragraph;
        }
        pending_paragraph_break = false;
        prev_raw_len = cur.len();
        prev_had_tab = cur_has_tab;
        prev_was_heading = cur[0] == b'#' as u16;
    }

    (acc.out_u16, line_map)
}

/// 2D geometry-first smart paragraph merge with automatic fallback to text heuristic.
pub fn smart_merge_paragraphs_with_layout_u16(
    lines: &[OcrLayoutLine<'_>],
    explicit_blank_before: &[u8],
    want_map: bool,
) -> (Vec<u16>, Vec<i32>) {
    let mut line_map = if want_map { vec![-1i32; lines.len()] } else { Vec::new() };
    if lines.is_empty() {
        return (Vec::new(), line_map);
    }

    let mut wide_lines: Vec<Vec<u16>> = Vec::with_capacity(lines.len());
    for ln in lines {
        let mut w: Vec<u16> = String::from_utf8_lossy(ln.text).encode_utf16().collect();
        if w.last() == Some(&(b'\r' as u16)) {
            w.pop();
        }
        wide_lines.push(w);
    }

    let is_explicit_blank = |i: usize| -> bool {
        i < explicit_blank_before.len() && explicit_blank_before[i] != 0
    };

    if !lines_have_usable_geometry(lines, &wide_lines) {
        let mut joined = Vec::new();
        for (i, w) in wide_lines.iter().enumerate() {
            if i > 0 {
                if is_explicit_blank(i) {
                    joined.extend_from_slice(&[b'\n' as u16, b'\n' as u16]);
                } else {
                    joined.push(b'\n' as u16);
                }
            }
            joined.extend_from_slice(w);
        }
        let (merged, text_map) = smart_merge_paragraphs_text_u16(&joined, want_map);
        if want_map {
            let mut phys_idx = 0usize;
            for i in 0..wide_lines.len() {
                if i > 0 && is_explicit_blank(i) {
                    phys_idx += 1;
                }
                if phys_idx < text_map.len() {
                    line_map[i] = text_map[phys_idx];
                }
                phys_idx += 1;
            }
        }
        return (merged, line_map);
    }

    let region_stats = analyze_region_geometries(lines, &wide_lines);
    let mut acc = MergeAccumulator::with_capacity(lines.len() * 16);
    let mut paragraph = -1i32;
    let mut prev_idx: Option<usize> = None;
    let mut prev_had_tab = false;
    let mut prev_was_heading = false;

    for (i, line) in lines.iter().enumerate() {
        let cur = trim_ocr_line_u16(&wide_lines[i]);
        if cur.is_empty() {
            continue;
        }

        let cur_has_tab = wide_lines[i].contains(&(b'\t' as u16));
        let cur_is_list = looks_like_list_or_heading_text_u16(cur);
        let leading_spaces = wide_lines[i].iter().position(|&c| c != b' ' as u16);
        let text_indented = matches!(leading_spaces, Some(n) if n >= 4) || cur[0] == 0x3000;
        let displayed: &[u16] = if cur_has_tab || text_indented {
            &wide_lines[i]
        } else {
            cur
        };

        let st_opt = region_stats.get(&line.layout_region_id).copied();
        let st = st_opt.unwrap_or_default();
        let cur_box = line.box_rect;
        let cur_has_box = cur_box.is_valid();

        let mut cur_is_large_heading = false;
        let mut cur_is_centered_heading = false;
        if st_opt.is_some() && cur_has_box {
            cur_is_large_heading = st.valid_count >= 2
                && st.col_width >= st.median_h * 4.0
                && (cur_box.h as f32) > st.median_h * 1.28;
            if st.body_count >= 3
                && st.col_width >= st.median_h * 8.0
                && (cur_box.w as f32) < st.col_width * 0.72
            {
                let left_margin = cur_box.x as f32 - st.col_left;
                let right_margin = st.col_right - (cur_box.x as f64 + cur_box.w as f64) as f32;
                let symmetry_tol = (st.median_h * 1.5).max(st.col_width * 0.14);
                cur_is_centered_heading = left_margin >= st.median_h * 1.8
                    && right_margin >= st.median_h * 1.8
                    && (left_margin - right_margin).abs() <= symmetry_tol;
            }
        }
        let cur_is_heading = cur[0] == b'#' as u16 || cur_is_large_heading || cur_is_centered_heading;
        let explicit_blank = is_explicit_blank(i);

        if acc.is_empty() {
            paragraph += 1;
            acc.push_u16_slice(displayed);
        } else if let Some(p_idx) = prev_idx {
            let prev_line = &lines[p_idx];
            let prev_box = prev_line.box_rect;
            let prev_has_box = prev_box.is_valid();
            let cross_region = line.layout_region_id != prev_line.layout_region_id;

            let mut has_visual_paragraph_gap = false;
            let mut geom_first_line_indent = false;
            let mut prev_ended_short_geom = false;

            if !cross_region && st_opt.is_some() && cur_has_box && prev_has_box {
                let dy = ((cur_box.y as i64) - (prev_box.y as i64 + prev_box.h as i64)) as f32;
                has_visual_paragraph_gap = dy >= (st.median_gap * 2.15).max(st.median_h * 0.58)
                    && (dy - st.median_gap) >= 4.0_f32.max(st.median_h * 0.28);

                if st.col_width >= st.median_h * 6.0 {
                    let cur_indent = cur_box.x as f32 - st.col_left;
                    let step_indent = ((cur_box.x as i64) - (prev_box.x as i64)) as f32;
                    geom_first_line_indent = !cur_is_centered_heading
                        && cur_indent >= st.median_h * 1.35
                        && step_indent >= st.median_h * 0.85;

                    let prev_right_gap =
                        st.col_right - (prev_box.x as f64 + prev_box.w as f64) as f32;
                    let prev_reached_edge =
                        prev_right_gap <= (st.median_h * 2.2).max(st.col_width * 0.18);
                    prev_ended_short_geom = !prev_reached_edge
                        && acc
                            .last_u16()
                            .map(is_sentence_terminal_punct_u16)
                            .unwrap_or(false);
                }
            }

            if explicit_blank || cross_region {
                paragraph += 1;
                acc.push_ascii_bytes(b"\n\n");
                acc.push_u16_slice(displayed);
            } else if prev_had_tab || cur_has_tab {
                paragraph += 1;
                acc.push_ascii_bytes(b"\n");
                acc.push_u16_slice(displayed);
            } else if has_visual_paragraph_gap {
                paragraph += 1;
                acc.push_ascii_bytes(b"\n\n");
                acc.push_u16_slice(displayed);
            } else if prev_was_heading || cur_is_heading {
                paragraph += 1;
                acc.push_ascii_bytes(b"\n");
                acc.push_u16_slice(displayed);
            } else if acc.should_seamless_join(
                cur,
                if prev_has_box { Some(prev_box) } else { None },
                if cur_has_box { Some(cur_box) } else { None },
            ) {
                acc.push_u16_slice(cur);
            } else if cur_is_list || text_indented || geom_first_line_indent || prev_ended_short_geom
            {
                paragraph += 1;
                acc.push_ascii_bytes(b"\n");
                acc.push_u16_slice(displayed);
            } else {
                acc.append_smart_joined_segment(cur);
            }
        }

        if want_map {
            line_map[i] = paragraph;
        }
        prev_idx = Some(i);
        prev_had_tab = cur_has_tab;
        prev_was_heading = cur_is_heading;
    }

    (acc.out_u16, line_map)
}

/// Formats pure UTF-16 multi-line text according to line-break mode constant.
pub fn format_text_for_line_break_mode_u16(
    raw: &[u16],
    mode: i32,
    want_map: bool,
) -> (Vec<u16>, Vec<i32>) {
    if raw.is_empty() {
        return (Vec::new(), Vec::new());
    }
    if mode == LINE_BREAK_MODE_PRESERVE {
        let mut map = Vec::new();
        if want_map {
            let mut pos = 0usize;
            let mut row = 0i32;
            while pos <= raw.len() {
                let nl = raw[pos..].iter().position(|&c| c == b'\n' as u16).map(|d| pos + d);
                let mut seg = match nl {
                    Some(i) => &raw[pos..i],
                    None => &raw[pos..],
                };
                if seg.last() == Some(&(b'\r' as u16)) {
                    seg = &seg[..seg.len() - 1];
                }
                if seg.is_empty() {
                    map.push(-1);
                } else {
                    map.push(row);
                    row += 1;
                }
                match nl {
                    Some(i) => pos = i + 1,
                    None => break,
                }
            }
        }
        return (raw.to_vec(), map);
    }

    if mode == LINE_BREAK_MODE_SMART_MERGE {
        return smart_merge_paragraphs_text_u16(raw, want_map);
    }

    // LINE_BREAK_MODE_SINGLE_LINE
    let mut acc = MergeAccumulator::with_capacity(raw.len());
    let mut map = Vec::new();
    let mut pos = 0usize;
    while pos <= raw.len() {
        let sep = raw[pos..]
            .iter()
            .position(|&c| c == b'\r' as u16 || c == b'\n' as u16)
            .map(|d| pos + d);
        let seg = match sep {
            Some(i) => &raw[pos..i],
            None => &raw[pos..],
        };
        let cur = trim_ocr_line_u16(seg);
        if want_map {
            map.push(if cur.is_empty() { -1 } else { 0 });
        }
        if !cur.is_empty() {
            if acc.is_empty() {
                acc.push_u16_slice(cur);
            } else if acc.should_seamless_join(cur, None, None) {
                acc.push_u16_slice(cur);
            } else {
                acc.append_smart_joined_segment(cur);
            }
        }
        match sep {
            Some(i) => {
                pos = i + 1;
                if raw[i] == b'\r' as u16 && pos < raw.len() && raw[pos] == b'\n' as u16 {
                    pos += 1;
                }
            }
            None => break,
        }
    }
    (acc.out_u16, map)
}

/// Formats 2D layout OCR lines according to line-break mode constant.
pub fn format_layout_for_line_break_mode_u16(
    lines: &[OcrLayoutLine<'_>],
    mode: i32,
    explicit_blank_before: &[u8],
    want_map: bool,
) -> (Vec<u16>, Vec<i32>) {
    if lines.is_empty() {
        return (Vec::new(), Vec::new());
    }
    if mode == LINE_BREAK_MODE_SMART_MERGE {
        return smart_merge_paragraphs_with_layout_u16(lines, explicit_blank_before, want_map);
    }

    let mut line_map = if want_map { vec![-1i32; lines.len()] } else { Vec::new() };
    let is_explicit_blank = |i: usize| -> bool {
        i < explicit_blank_before.len() && explicit_blank_before[i] != 0
    };

    if mode == LINE_BREAK_MODE_PRESERVE {
        let mut out = Vec::new();
        let mut row = 0i32;
        for (i, ln) in lines.iter().enumerate() {
            let mut w: Vec<u16> = String::from_utf8_lossy(ln.text).encode_utf16().collect();
            if w.last() == Some(&(b'\r' as u16)) {
                w.pop();
            }
            if i > 0 {
                if is_explicit_blank(i) {
                    out.extend_from_slice(&[b'\r' as u16, b'\n' as u16, b'\r' as u16, b'\n' as u16]);
                } else {
                    out.extend_from_slice(&[b'\r' as u16, b'\n' as u16]);
                }
            }
            if want_map {
                if w.is_empty() {
                    line_map[i] = -1;
                } else {
                    line_map[i] = row;
                    row += 1;
                }
            }
            out.extend_from_slice(&w);
        }
        return (out, line_map);
    }

    // LINE_BREAK_MODE_SINGLE_LINE
    let mut acc = MergeAccumulator::with_capacity(lines.len() * 16);
    for (i, ln) in lines.iter().enumerate() {
        let w: Vec<u16> = String::from_utf8_lossy(ln.text).encode_utf16().collect();
        let cur = trim_ocr_line_u16(&w);
        if cur.is_empty() {
            continue;
        }
        if want_map {
            line_map[i] = 0;
        }
        if acc.is_empty() {
            acc.push_u16_slice(cur);
        } else if acc.should_seamless_join(cur, None, None) {
            acc.push_u16_slice(cur);
        } else {
            acc.append_smart_joined_segment(cur);
        }
    }
    (acc.out_u16, line_map)
}

#[cfg(test)]
mod tests {
    use super::*;

    fn u16s(s: &str) -> Vec<u16> {
        s.encode_utf16().collect()
    }

    #[test]
    fn layout_fallback_cross_region_tab_and_centered_heading() {
        // No usable boxes -> falls back to text heuristic while preserving explicit blank lines.
        let no_geom = vec![
            OcrLayoutLine { text: b"alpha", box_rect: OcrRect::default(), layout_region_id: 0 },
            OcrLayoutLine { text: b"beta", box_rect: OcrRect::default(), layout_region_id: 0 },
            OcrLayoutLine { text: b"gamma", box_rect: OcrRect::default(), layout_region_id: 0 },
        ];
        let (fb_text, fb_map) = smart_merge_paragraphs_with_layout_u16(&no_geom, &[0, 0, 1], true);
        assert_eq!(String::from_utf16_lossy(&fb_text), "alpha beta\n\ngamma");
        assert_eq!(fb_map, vec![0, 0, 1]);

        // Cross-region breaks with \n\n; tab lines break with \n; centered heading breaks with \n.
        let lines = vec![
            OcrLayoutLine { text: b"Centered", box_rect: OcrRect { x: 130, y: 10, w: 60, h: 16 }, layout_region_id: 0 },
            OcrLayoutLine { text: b"body line one", box_rect: OcrRect { x: 20, y: 30, w: 280, h: 16 }, layout_region_id: 0 },
            OcrLayoutLine { text: b"body line two", box_rect: OcrRect { x: 20, y: 50, w: 280, h: 16 }, layout_region_id: 0 },
            OcrLayoutLine { text: b"body line three", box_rect: OcrRect { x: 20, y: 70, w: 280, h: 16 }, layout_region_id: 0 },
            OcrLayoutLine { text: b"colA\tcolB", box_rect: OcrRect { x: 20, y: 90, w: 280, h: 16 }, layout_region_id: 0 },
            OcrLayoutLine { text: b"next region", box_rect: OcrRect { x: 400, y: 10, w: 200, h: 16 }, layout_region_id: 1 },
        ];
        let (merged, map) = smart_merge_paragraphs_with_layout_u16(&lines, &[], true);
        assert_eq!(
            String::from_utf16_lossy(&merged),
            "Centered\nbody line one body line two body line three\ncolA\tcolB\n\nnext region"
        );
        assert_eq!(map, vec![0, 1, 1, 1, 2, 3]);
    }

    #[test]
    fn format_text_and_layout_modes() {
        let raw = u16s("line 1\r\n\r\n\"url\": \"https://a.test/\r\nb/c\"");
        let (p_txt, p_map) = format_text_for_line_break_mode_u16(&raw, LINE_BREAK_MODE_PRESERVE, true);
        assert_eq!(p_txt, raw);
        assert_eq!(p_map, vec![0, -1, 1, 2]);

        let (s_txt, s_map) = format_text_for_line_break_mode_u16(&raw, LINE_BREAK_MODE_SINGLE_LINE, true);
        assert_eq!(String::from_utf16_lossy(&s_txt), "line 1 \"url\": \"https://a.test/b/c\"");
        assert_eq!(s_map, vec![0, -1, 0, 0]);

        let layout = vec![
            OcrLayoutLine { text: b"hello", box_rect: OcrRect::default(), layout_region_id: 0 },
            OcrLayoutLine { text: b"", box_rect: OcrRect::default(), layout_region_id: 0 },
            OcrLayoutLine { text: b"world", box_rect: OcrRect::default(), layout_region_id: 0 },
        ];
        let (lp_txt, lp_map) = format_layout_for_line_break_mode_u16(
            &layout,
            LINE_BREAK_MODE_PRESERVE,
            &[0, 0, 1],
            true,
        );
        assert_eq!(String::from_utf16_lossy(&lp_txt), "hello\r\n\r\n\r\nworld");
        assert_eq!(lp_map, vec![0, -1, 1]);

        let (ls_txt, ls_map) = format_layout_for_line_break_mode_u16(
            &layout,
            LINE_BREAK_MODE_SINGLE_LINE,
            &[],
            true,
        );
        assert_eq!(String::from_utf16_lossy(&ls_txt), "hello world");
        assert_eq!(ls_map, vec![0, -1, 0]);
    }
}
