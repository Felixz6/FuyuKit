#![forbid(unsafe_code)]
//! Pure Rust non-OpenCV helpers for `DeepOcrEnginePostprocess.cpp`:
//! - Greedy CTC span decoding with softmax probability fast-path
//! - Normalized character interval computation
//! - Conservative structured-JSON punctuation normalization (1:1 codepoint safe)
//!
//! Zero external dependencies and zero `unsafe`.

#[derive(Clone, Copy, Debug, Default, PartialEq)]
#[repr(C)]
pub struct CtcSpan {
    pub class_idx: i32,
    pub start_step: i32,
    pub end_step: i32,
    pub peak_step: i32,
    pub peak_prob: f32,
    pub norm_left: f32,
    pub norm_right: f32,
}

/// Decodes a contiguous row-major `rows x cols` f32 CTC tensor into collapsed non-blank spans.
/// Returns `(spans, valid_steps)`.
pub fn decode_ctc_greedy_spans(
    data: &[f32],
    rows: usize,
    cols: usize,
    valid_width_ratio: f32,
) -> (Vec<CtcSpan>, f32) {
    if rows == 0 || cols <= 1 {
        return (Vec::new(), 1.0);
    }
    let Some(expected) = rows.checked_mul(cols) else {
        return (Vec::new(), 1.0);
    };
    if data.len() < expected {
        return (Vec::new(), 1.0);
    }

    let safe_valid_ratio = valid_width_ratio.clamp(0.05, 1.0);
    let valid_steps = 1.0_f32.max(rows as f32 * safe_valid_ratio);
    let scan_steps = if safe_valid_ratio < 0.99 {
        rows.min(valid_steps.ceil() as usize + 2)
    } else {
        rows
    };

    let mut spans: Vec<CtcSpan> = Vec::with_capacity(scan_steps.min(256));

    // Exact softmax distribution probe at t = 0:
    // If non-negative and summing to ~1, any probability > 0.50 is guaranteed global argmax.
    let mut is_normalized_prob = false;
    if scan_steps > 0 {
        let row0 = &data[..cols];
        let mut min_v = row0[0];
        let mut sum_v = 0.0_f64;
        let mut all_finite = true;
        for &v in row0 {
            if !v.is_finite() {
                all_finite = false;
                break;
            }
            if v < min_v {
                min_v = v;
            }
            sum_v += v as f64;
        }
        is_normalized_prob = all_finite && min_v >= -0.002 && sum_v >= 0.96 && sum_v <= 1.04;
    }

    let mut prev_idx = 0i32;
    for t in 0..scan_steps {
        let row = &data[t * cols..(t + 1) * cols];
        if is_normalized_prob && row[0] > 0.50 {
            prev_idx = 0;
            continue;
        }

        let mut best_idx = 0usize;
        let mut best_val = row[0];
        if is_normalized_prob {
            for (c, &v) in row.iter().enumerate().skip(1) {
                if v > best_val {
                    best_val = v;
                    best_idx = c;
                    if v > 0.50 {
                        break;
                    }
                }
            }
        } else {
            for (c, &v) in row.iter().enumerate().skip(1) {
                if v > best_val {
                    best_val = v;
                    best_idx = c;
                }
            }
        }

        let best_i32 = best_idx as i32;
        if best_idx > 0 {
            let mut prob = best_val;
            if !is_normalized_prob && (best_val > 1.001 || row[0] < -0.001) {
                let mut sum_exp = 0.0_f64;
                for &v in row {
                    sum_exp += ((v - best_val) as f64).exp();
                }
                prob = if sum_exp > 0.0 && sum_exp.is_finite() {
                    (1.0 / sum_exp) as f32
                } else {
                    0.0
                };
            }
            prob = prob.clamp(0.0, 1.0);

            if best_i32 == prev_idx {
                if let Some(back) = spans.last_mut() {
                    back.end_step = t as i32;
                    if prob > back.peak_prob {
                        back.peak_prob = prob;
                        back.peak_step = t as i32;
                    }
                }
            } else {
                spans.push(CtcSpan {
                    class_idx: best_i32,
                    start_step: t as i32,
                    end_step: t as i32,
                    peak_step: t as i32,
                    peak_prob: prob,
                    norm_left: 0.0,
                    norm_right: 0.0,
                });
            }
        }
        prev_idx = best_i32;
    }

    (spans, valid_steps)
}

/// Computes non-overlapping normalized `[norm_left, norm_right]` intervals for filtered CTC spans.
pub fn compute_ctc_char_intervals(spans: &mut [CtcSpan], valid_steps: f32) {
    let n = spans.len();
    if n == 0 {
        return;
    }
    let safe_steps = if valid_steps.is_finite() && valid_steps > 0.0 {
        valid_steps
    } else {
        1.0
    };

    let mut centers = Vec::with_capacity(n);
    for sp in spans.iter() {
        let mid_step = 0.5_f32 * (sp.start_step + sp.end_step) as f32 + 0.5_f32;
        centers.push((mid_step / safe_steps).clamp(0.0, 1.0));
    }

    for i in 0..n {
        let span_half = (spans[i].end_step - spans[i].start_step + 1) as f32 / (2.0 * safe_steps);
        let neighbor_half = if n > 1 {
            if i == 0 {
                (centers[1] - centers[0]) * 0.5
            } else if i + 1 == n {
                (centers[n - 1] - centers[n - 2]) * 0.5
            } else {
                ((centers[i] - centers[i - 1]) + (centers[i + 1] - centers[i])) * 0.25
            }
        } else {
            0.45 / n as f32
        };
        let half_w = span_half.max(0.005_f32.max(neighbor_half));

        let mut left = 0.0_f32.max(centers[i] - half_w);
        let mut right = 1.0_f32.min(centers[i] + half_w);
        if i > 0 {
            let mid_prev = 0.5 * (centers[i - 1] + centers[i]);
            left = left.max(mid_prev);
        }
        if i + 1 < n {
            let mid_next = 0.5 * (centers[i] + centers[i + 1]);
            right = right.min(mid_next);
        }
        if right <= left {
            right = 1.0_f32.min(left + 1.0 / (n as f32 + 1.0));
            if right <= left {
                left = 0.0_f32.max(right - 0.01);
            }
        }
        spans[i].norm_left = left;
        spans[i].norm_right = right;
    }
}

// ── Structured JSON punctuation normalization ────────────────────────────────

#[inline]
fn is_ascii_key_char(c: char, is_first: bool) -> bool {
    if is_first {
        c.is_ascii_alphabetic() || c == '_' || c == '@' || c == '$'
    } else {
        c.is_ascii_alphanumeric() || c == '_' || c == '.' || c == '-' || c == ' '
    }
}

#[inline]
fn is_smart_or_ascii_quote(c: char) -> bool {
    matches!(c, '"' | '\u{201C}' | '\u{201D}')
}

#[inline]
fn is_colon_or_fw_colon(c: char) -> bool {
    matches!(c, ':' | '\u{FF1A}')
}

fn match_ascii_json_key_colon(cps: &[char], open_quote_idx: usize) -> Option<usize> {
    let n = cps.len();
    if open_quote_idx + 3 >= n || !is_smart_or_ascii_quote(cps[open_quote_idx]) {
        return None;
    }
    let mut i = open_quote_idx + 1;
    if !is_ascii_key_char(cps[i], true) {
        return None;
    }
    let mut key_len = 0usize;
    while i < n && !is_smart_or_ascii_quote(cps[i]) {
        key_len += 1;
        if !is_ascii_key_char(cps[i], false) || key_len > 48 {
            return None;
        }
        i += 1;
    }
    if i >= n || key_len == 0 || !is_smart_or_ascii_quote(cps[i]) {
        return None;
    }
    i += 1; // skip closing quote
    while i < n && cps[i] == ' ' {
        i += 1;
    }
    if i < n && is_colon_or_fw_colon(cps[i]) {
        Some(i)
    } else {
        None
    }
}

/// Normalizes OCR-misread structural JSON punctuation while preserving 1:1 Unicode
/// codepoint count and leaving natural-language prose and string values untouched.
/// Returns `Some(rebuilt_utf8)` only if at least one character changed.
pub fn normalize_structured_json_punctuation(text: &str) -> Option<String> {
    if text.is_empty() {
        return None;
    }
    let mut cps: Vec<char> = text.chars().collect();
    if cps.len() < 5 {
        return None;
    }

    let has_json_key_colon = (0..cps.len()).any(|i| match_ascii_json_key_colon(&cps, i).is_some());
    if !has_json_key_colon {
        return None;
    }

    let mut changed = false;

    // 1. Smart quotes -> ASCII '"'
    for ch in &mut cps {
        if *ch == '\u{201C}' || *ch == '\u{201D}' {
            *ch = '"';
            changed = true;
        }
    }

    // 2. Structural fullwidth colon right after JSON key -> ':'
    for i in 0..cps.len() {
        if let Some(colon_idx) = match_ascii_json_key_colon(&cps, i) {
            if cps[colon_idx] == '\u{FF1A}' {
                cps[colon_idx] = ':';
                changed = true;
            }
        }
    }

    // 3. Structural fullwidth comma ending a JSON value -> ','
    for i in 1..cps.len() {
        if cps[i] != '\u{FF0C}' {
            continue;
        }
        let prev = cps[i - 1];
        let prev_ends_value = matches!(prev, '"' | ']' | '}' | '0'..='9');
        if !prev_ends_value {
            continue;
        }
        let mut next = i + 1;
        while next < cps.len() && cps[next] == ' ' {
            next += 1;
        }
        if next >= cps.len() || cps[next] == '"' {
            cps[i] = ',';
            changed = true;
        }
    }

    // 4a. Leading `("Key":` / `f"Key":` -> `{"Key":`
    {
        let mut p = 0usize;
        while p < cps.len() && cps[p] == ' ' {
            p += 1;
        }
        if p < cps.len() && (cps[p] == '(' || cps[p] == 'f') {
            let mut q = p + 1;
            while q < cps.len() && cps[q] == ' ' {
                q += 1;
            }
            if match_ascii_json_key_colon(&cps, q).is_some() {
                cps[p] = '{';
                changed = true;
            }
        }
    }

    // 4b. Array-of-objects `[("Key":` / `[f"Key":` -> `[{"Key":` and `)]` -> `}]`
    let mut has_array_obj_open = false;
    for i in 0..cps.len().saturating_sub(1) {
        if cps[i] == '[' && (cps[i + 1] == '(' || cps[i + 1] == 'f') {
            let mut q = i + 2;
            while q < cps.len() && cps[q] == ' ' {
                q += 1;
            }
            if match_ascii_json_key_colon(&cps, q).is_some() {
                cps[i + 1] = '{';
                has_array_obj_open = true;
                changed = true;
            }
        } else if cps[i] == '[' && cps[i + 1] == '{' {
            has_array_obj_open = true;
        }
    }
    if has_array_obj_open {
        for i in 0..cps.len().saturating_sub(1) {
            if cps[i] == ')' && cps[i + 1] == ']' {
                cps[i] = '}';
                changed = true;
            }
        }
    }

    // 4c. Nested object start `"key": f` (EOL) or `"key": f"childKey":` -> `"key": {`
    for i in 0..cps.len() {
        let Some(colon_idx) = match_ascii_json_key_colon(&cps, i) else {
            continue;
        };
        let mut v = colon_idx + 1;
        while v < cps.len() && cps[v] == ' ' {
            v += 1;
        }
        if v < cps.len() && (cps[v] == 'f' || cps[v] == '(') {
            let mut after = v + 1;
            while after < cps.len() && cps[after] == ' ' {
                after += 1;
            }
            if after >= cps.len() || match_ascii_json_key_colon(&cps, after).is_some() {
                cps[v] = '{';
                changed = true;
            }
        }
    }

    if changed {
        let mut out = String::with_capacity(text.len());
        for ch in cps {
            out.push(ch);
        }
        Some(out)
    } else {
        None
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn ctc_greedy_collapse_and_intervals() {
        // T=12, C=4 (0=blank, 1='a', 2='b', 3=space)
        let mut logits = vec![-4.0_f32; 12 * 4];
        for t in 0..12 {
            logits[t * 4] = 4.0;
        }
        let mut set = |t: usize, cls: usize| {
            logits[t * 4] = -4.0;
            logits[t * 4 + cls] = 6.0;
        };
        set(1, 1);
        set(2, 1);
        set(4, 1);
        set(7, 2);
        let (mut spans, valid_steps) = decode_ctc_greedy_spans(&logits, 12, 4, 0.9);
        assert_eq!(spans.len(), 3);
        assert_eq!(spans[0].class_idx, 1);
        assert_eq!(spans[0].start_step, 1);
        assert_eq!(spans[0].end_step, 2);
        assert_eq!(spans[1].class_idx, 1);
        assert_eq!(spans[2].class_idx, 2);
        assert!(spans[0].peak_prob > 0.95);
        compute_ctc_char_intervals(&mut spans, valid_steps);
        for i in 0..2 {
            assert!(spans[i].norm_left < spans[i].norm_right);
            assert!(spans[i].norm_right <= spans[i + 1].norm_left + 1e-4);
        }
    }

    #[test]
    fn structured_json_punctuation_and_prose_guard() {
        let input = "(\u{201C}Key\u{201D}\u{FF1A}\u{201C}值，含：中文\u{201D}\u{FF0C}\"Items\":[f\"A\":1)]}";
        let out = normalize_structured_json_punctuation(input).unwrap();
        assert_eq!(out, "{\"Key\":\"值，含：中文\",\"Items\":[{\"A\":1}]}");
        assert_eq!(out.chars().count(), input.chars().count());

        assert_eq!(normalize_structured_json_punctuation("\"flag\": false, \"code\": \"f\""), None);
        assert_eq!(normalize_structured_json_punctuation("“你好”，她说：“今天天气很好。”"), None);
    }
}
