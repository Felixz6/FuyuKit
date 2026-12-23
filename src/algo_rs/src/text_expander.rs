#![forbid(unsafe_code)]
//! Pure UTF-16 sliding-window text expander matcher & 14-macro template engine.
//!
//! 1:1 safe Rust port of `src/text_expander/TextExpanderMatcher.h`:
//! - Longest-Match-First across Immediate and Delimiter trigger modes
//! - 8-locale fullwidth/halfwidth/CJK-punctuation equivalence & Unicode case folding
//! - Multi-script word boundary guard (Latin, accented European, Cyrillic, Hangul)
//! - Single-pass macro expansion immune to recursive clipboard injection
//! - Surrogate-safe & CRLF-aware editor step counting

pub const MAX_BUFFER_LENGTH: usize = 64;
pub const DEFAULT_MAX_CLIPBOARD_CHARS: usize = 4096;

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
#[repr(i32)]
pub enum TriggerMode {
    Immediate = 0,
    Delimiter = 1,
}

#[derive(Clone, Copy, Debug)]
pub struct LocalDateTime {
    pub year: i32,
    pub month: i32,
    pub day: i32,
    pub hour: i32,
    pub minute: i32,
    pub second: i32,
    pub weekday: i32,
    pub unix_seconds: i64,
}

#[derive(Clone, Debug)]
pub struct CompiledRule {
    pub rule_index: u32,
    pub mode: TriggerMode,
    pub case_sensitive: bool,
    pub fullwidth_sensitive: bool,
    pub trigger_w: Vec<u16>,
    pub normalized_trigger_w: Vec<u16>,
    pub trigger_steps: usize,
    pub requires_word_boundary_before: bool,
}

#[derive(Clone, Debug)]
pub struct MatchHit {
    pub rule_index: u32,
    pub erase_count: usize,
    pub delimiter_char: u16,
    pub triggered_by_delimiter: bool,
}

#[derive(Clone, Debug, Default)]
pub struct ExpandedOutput {
    pub text: Vec<u16>,
    pub move_left_steps: usize,
}

#[inline]
pub fn is_high_surrogate(ch: u16) -> bool {
    (0xD800..=0xDBFF).contains(&ch)
}

#[inline]
pub fn is_low_surrogate(ch: u16) -> bool {
    (0xDC00..=0xDFFF).contains(&ch)
}

/// Fullwidth ASCII & common CJK IME same-key punctuation -> ASCII halfwidth.
#[inline]
pub fn fold_halfwidth_u16(ch: u16) -> u16 {
    if (0xFF01..=0xFF5E).contains(&ch) {
        return ch - 0xFEE0;
    }
    if ch == 0x3000 {
        return b' ' as u16;
    }
    match ch {
        0x3001 => b'\\' as u16,
        0x3002 => b'.' as u16,
        0x300A => b'<' as u16,
        0x300B => b'>' as u16,
        0x3010 => b'[' as u16,
        0x3011 => b']' as u16,
        0x300C | 0x300D | 0x201C | 0x201D => b'"' as u16,
        0x2018 | 0x2019 => b'\'' as u16,
        0xFFE5 => b'$' as u16,
        0x2014 => b'-' as u16,
        0x2026 => b'.' as u16,
        0x00B7 => b'`' as u16,
        _ => ch,
    }
}

/// Locale-independent case folding covering ASCII, Latin-1 Supplement, and Cyrillic.
#[inline]
pub fn fold_case_unicode_u16(ch: u16) -> u16 {
    if (b'A' as u16..=b'Z' as u16).contains(&ch) {
        return ch - b'A' as u16 + b'a' as u16;
    }
    if (0x00C0..=0x00D6).contains(&ch) || (0x00D8..=0x00DE).contains(&ch) {
        return ch + 0x0020;
    }
    if (0x0410..=0x042F).contains(&ch) {
        return ch + 0x0020;
    }
    if ch == 0x0401 {
        return 0x0451;
    }
    ch
}

#[inline]
pub fn normalize_rule_char(ch: u16, case_sensitive: bool, fullwidth_sensitive: bool) -> u16 {
    let mut c = ch;
    if !fullwidth_sensitive {
        c = fold_halfwidth_u16(c);
    }
    if !case_sensitive {
        c = fold_case_unicode_u16(c);
    }
    c
}

pub fn normalize_rule_utf16(input: &[u16], case_sensitive: bool, fullwidth_sensitive: bool) -> Vec<u16> {
    input
        .iter()
        .map(|&ch| normalize_rule_char(ch, case_sensitive, fullwidth_sensitive))
        .collect()
}

#[inline]
pub fn is_word_char_u16(ch: u16) -> bool {
    let u = fold_halfwidth_u16(ch);
    if (b'0' as u16..=b'9' as u16).contains(&u)
        || (b'A' as u16..=b'Z' as u16).contains(&u)
        || (b'a' as u16..=b'z' as u16).contains(&u)
        || u == b'_' as u16
    {
        return true;
    }
    if (0x00C0..=0x024F).contains(&u) && u != 0x00D7 && u != 0x00F7 {
        return true;
    }
    if (0x0400..=0x04FF).contains(&u) {
        return true;
    }
    if (0xAC00..=0xD7A3).contains(&u) || (0x3131..=0x318E).contains(&u) {
        return true;
    }
    false
}

#[inline]
pub fn is_delimiter_u16(ch: u16) -> bool {
    ch == b' ' as u16 || ch == b'\t' as u16 || ch == b'\r' as u16 || ch == b'\n' as u16 || ch == 0x3000
}

#[inline]
pub fn canonical_delimiter_u16(ch: u16) -> u16 {
    if ch == b'\r' as u16 {
        b'\n' as u16
    } else {
        ch
    }
}

/// RFC 3629 UTF-8 -> UTF-16 replacing malformed sequences with U+FFFD.
pub fn utf8_to_utf16(utf8: &[u8]) -> Vec<u16> {
    let mut out = Vec::with_capacity(utf8.len());
    let mut i = 0;
    let n = utf8.len();
    while i < n {
        let b0 = utf8[i];
        let mut cp: u32 = 0xFFFD;
        if b0 < 0x80 {
            cp = b0 as u32;
            i += 1;
        } else if (b0 & 0xE0) == 0xC0 && i + 1 < n {
            let b1 = utf8[i + 1];
            if (b1 & 0xC0) == 0x80 {
                let cand = (((b0 & 0x1F) as u32) << 6) | ((b1 & 0x3F) as u32);
                if cand >= 0x80 {
                    cp = cand;
                }
                i += 2;
            } else {
                i += 1;
            }
        } else if (b0 & 0xF0) == 0xE0 && i + 2 < n {
            let b1 = utf8[i + 1];
            let b2 = utf8[i + 2];
            if (b1 & 0xC0) == 0x80 && (b2 & 0xC0) == 0x80 {
                let cand = (((b0 & 0x0F) as u32) << 12)
                    | (((b1 & 0x3F) as u32) << 6)
                    | ((b2 & 0x3F) as u32);
                if cand >= 0x800 && !(0xD800..=0xDFFF).contains(&cand) {
                    cp = cand;
                }
                i += 3;
            } else {
                i += 1;
            }
        } else if (b0 & 0xF8) == 0xF0 && i + 3 < n {
            let b1 = utf8[i + 1];
            let b2 = utf8[i + 2];
            let b3 = utf8[i + 3];
            if (b1 & 0xC0) == 0x80 && (b2 & 0xC0) == 0x80 && (b3 & 0xC0) == 0x80 {
                let cand = (((b0 & 0x07) as u32) << 18)
                    | (((b1 & 0x3F) as u32) << 12)
                    | (((b2 & 0x3F) as u32) << 6)
                    | ((b3 & 0x3F) as u32);
                if (0x10000..=0x10FFFF).contains(&cand) {
                    cp = cand;
                }
                i += 4;
            } else {
                i += 1;
            }
        } else {
            i += 1;
        }

        if cp <= 0xFFFF {
            out.push(cp as u16);
        } else {
            let v = cp - 0x10000;
            out.push((0xD800 + (v >> 10)) as u16);
            out.push((0xDC00 + (v & 0x3FF)) as u16);
        }
    }
    out
}

/// RFC 3629 UTF-16 -> UTF-8 replacing unpaired surrogates with U+FFFD.
pub fn utf16_to_utf8(utf16: &[u16]) -> Vec<u8> {
    let mut out = Vec::with_capacity(utf16.len());
    let mut i = 0;
    let n = utf16.len();
    while i < n {
        let u = utf16[i];
        let cp: u32;
        if is_high_surrogate(u) && i + 1 < n && is_low_surrogate(utf16[i + 1]) {
            let hi = (u - 0xD800) as u32;
            let lo = (utf16[i + 1] - 0xDC00) as u32;
            cp = 0x10000 + ((hi << 10) | lo);
            i += 2;
        } else if is_high_surrogate(u) || is_low_surrogate(u) {
            cp = 0xFFFD;
            i += 1;
        } else {
            cp = u as u32;
            i += 1;
        }

        if cp < 0x80 {
            out.push(cp as u8);
        } else if cp < 0x800 {
            out.push((0xC0 | (cp >> 6)) as u8);
            out.push((0x80 | (cp & 0x3F)) as u8);
        } else if cp < 0x10000 {
            out.push((0xE0 | (cp >> 12)) as u8);
            out.push((0x80 | ((cp >> 6) & 0x3F)) as u8);
            out.push((0x80 | (cp & 0x3F)) as u8);
        } else {
            out.push((0xF0 | (cp >> 18)) as u8);
            out.push((0x80 | ((cp >> 12) & 0x3F)) as u8);
            out.push((0x80 | ((cp >> 6) & 0x3F)) as u8);
            out.push((0x80 | (cp & 0x3F)) as u8);
        }
    }
    out
}

/// Counts logical editor cursor/backspace steps (`\r\n` = 1, surrogate pair = 1, else 1).
#[inline]
pub fn count_editor_steps(text: &[u16]) -> usize {
    let mut steps = 0;
    let mut i = 0;
    let n = text.len();
    while i < n {
        if text[i] == b'\r' as u16 && i + 1 < n && text[i + 1] == b'\n' as u16 {
            steps += 1;
            i += 2;
        } else if is_high_surrogate(text[i]) && i + 1 < n && is_low_surrogate(text[i + 1]) {
            steps += 1;
            i += 2;
        } else {
            steps += 1;
            i += 1;
        }
    }
    steps
}

#[inline]
pub fn truncate_safe_utf16(text: &[u16], max_units: usize) -> &[u16] {
    if text.len() <= max_units {
        return text;
    }
    if max_units == 0 {
        return &[];
    }
    let mut cut = max_units;
    if is_high_surrogate(text[cut - 1]) {
        cut -= 1;
    }
    &text[..cut]
}

#[inline]
pub fn trim_whitespace_u16(mut sv: &[u16]) -> &[u16] {
    let is_ws = |c: u16| {
        c == b' ' as u16 || c == b'\t' as u16 || c == b'\r' as u16 || c == b'\n' as u16 || c == 0x3000
    };
    while let Some(&first) = sv.first() {
        if is_ws(first) {
            sv = &sv[1..];
        } else {
            break;
        }
    }
    while let Some(&last) = sv.last() {
        if is_ws(last) {
            sv = &sv[..sv.len() - 1];
        } else {
            break;
        }
    }
    sv
}

/// Howard Hinnant civil date -> days since 1970-01-01.
#[inline]
pub fn days_from_civil(mut y: i32, m: i32, d: i32) -> i64 {
    if m <= 2 {
        y -= 1;
    }
    let y64 = y as i64;
    let era = if y64 >= 0 { y64 } else { y64 - 399 }.div_euclid(400);
    let yoe = (y64 - era * 400) as u32;
    let mp = (m + if m > 2 { -3 } else { 9 }) as u32;
    let doy = (153 * mp + 2) / 5 + (d as u32).saturating_sub(1);
    let doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    era * 146097 + doe as i64 - 719468
}

/// Howard Hinnant days since 1970-01-01 -> (year, month, day).
#[inline]
pub fn civil_from_days(z: i64) -> (i32, i32, i32) {
    let z = z + 719468;
    let era = if z >= 0 { z } else { z - 146096 }.div_euclid(146097);
    let doe = (z - era * 146097) as u32;
    let yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    let mut y = yoe as i32 + (era * 400) as i32;
    let doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    let mp = (5 * doy + 2) / 153;
    let d = doy - (153 * mp + 2) / 5 + 1;
    let m = if mp < 10 { mp + 3 } else { mp - 9 };
    if m <= 2 {
        y += 1;
    }
    (y, m as i32, d as i32)
}

#[inline]
pub fn compute_weekday(y: i32, m: i32, d: i32) -> i32 {
    let z = days_from_civil(y, m, d);
    let w = (z + 4).rem_euclid(7);
    w as i32
}

#[inline]
pub fn shift_date_by_days(base: LocalDateTime, delta_days: i32) -> LocalDateTime {
    let mut shifted = base;
    let target_days = days_from_civil(base.year, base.month, base.day) + delta_days as i64;
    let (y, m, d) = civil_from_days(target_days);
    shifted.year = y;
    shifted.month = m;
    shifted.day = d;
    shifted.weekday = compute_weekday(y, m, d);
    shifted
}

fn push_ascii_str_u16(out: &mut Vec<u16>, s: &str) {
    for b in s.bytes() {
        out.push(b as u16);
    }
}

fn push_str_u16(out: &mut Vec<u16>, s: &str) {
    for u in s.encode_utf16() {
        out.push(u);
    }
}

fn push_padded_i32(out: &mut Vec<u16>, val: i32, width: usize) {
    if val < 0 {
        let digits = (val as i64).unsigned_abs().to_string();
        out.push(b'-' as u16);
        let pad = width.saturating_sub(digits.len() + 1);
        for _ in 0..pad {
            out.push(b'0' as u16);
        }
        push_ascii_str_u16(out, &digits);
        return;
    }
    let digits = val.to_string();
    if digits.len() < width {
        for _ in 0..(width - digits.len()) {
            out.push(b'0' as u16);
        }
    }
    push_ascii_str_u16(out, &digits);
}

fn format_date_into(out: &mut Vec<u16>, dt: LocalDateTime) {
    push_padded_i32(out, dt.year, 4);
    out.push(b'-' as u16);
    push_padded_i32(out, dt.month, 2);
    out.push(b'-' as u16);
    push_padded_i32(out, dt.day, 2);
}

fn format_date_compact_into(out: &mut Vec<u16>, dt: LocalDateTime) {
    push_padded_i32(out, dt.year, 4);
    push_padded_i32(out, dt.month, 2);
    push_padded_i32(out, dt.day, 2);
}

fn format_date_slash_into(out: &mut Vec<u16>, dt: LocalDateTime) {
    push_padded_i32(out, dt.year, 4);
    out.push(b'/' as u16);
    push_padded_i32(out, dt.month, 2);
    out.push(b'/' as u16);
    push_padded_i32(out, dt.day, 2);
}

fn format_time_into(out: &mut Vec<u16>, dt: LocalDateTime) {
    push_padded_i32(out, dt.hour, 2);
    out.push(b':' as u16);
    push_padded_i32(out, dt.minute, 2);
}

fn format_time_sec_into(out: &mut Vec<u16>, dt: LocalDateTime) {
    push_padded_i32(out, dt.hour, 2);
    out.push(b':' as u16);
    push_padded_i32(out, dt.minute, 2);
    out.push(b':' as u16);
    push_padded_i32(out, dt.second, 2);
}

fn format_datetime_into(out: &mut Vec<u16>, dt: LocalDateTime) {
    format_date_into(out, dt);
    out.push(b' ' as u16);
    format_time_into(out, dt);
}

pub fn format_localized_weekday(dt: LocalDateTime, locale_code: &str) -> &'static str {
    let w = if (0..=6).contains(&dt.weekday) {
        dt.weekday as usize
    } else {
        compute_weekday(dt.year, dt.month, dt.day) as usize
    };
    let loc = locale_code.to_ascii_lowercase();
    const ZH_CN: [&str; 7] = ["星期日", "星期一", "星期二", "星期三", "星期四", "星期五", "星期六"];
    const ZH_TW: [&str; 7] = ["週日", "週一", "週二", "週三", "週四", "週五", "週六"];
    const JA: [&str; 7] = ["日曜日", "月曜日", "火曜日", "水曜日", "木曜日", "金曜日", "土曜日"];
    const KO: [&str; 7] = ["일요일", "월요일", "화요일", "수요일", "목요일", "금요일", "토요일"];
    const RU: [&str; 7] = [
        "воскресенье",
        "понедельник",
        "вторник",
        "среда",
        "четверг",
        "пятница",
        "суббота",
    ];
    const PT_BR: [&str; 7] = [
        "domingo",
        "segunda-feira",
        "terça-feira",
        "quarta-feira",
        "quinta-feira",
        "sexta-feira",
        "sábado",
    ];
    const ES: [&str; 7] = [
        "domingo",
        "lunes",
        "martes",
        "miércoles",
        "jueves",
        "viernes",
        "sábado",
    ];
    const EN: [&str; 7] = [
        "Sunday",
        "Monday",
        "Tuesday",
        "Wednesday",
        "Thursday",
        "Friday",
        "Saturday",
    ];

    if loc.starts_with("zh-tw") || loc.starts_with("zh-hk") || loc.starts_with("zh-mo") {
        ZH_TW[w]
    } else if loc.starts_with("zh") {
        ZH_CN[w]
    } else if loc.starts_with("ja") {
        JA[w]
    } else if loc.starts_with("ko") {
        KO[w]
    } else if loc.starts_with("ru") {
        RU[w]
    } else if loc.starts_with("pt") {
        PT_BR[w]
    } else if loc.starts_with("es") {
        ES[w]
    } else {
        EN[w]
    }
}

fn eq_u16_ascii(token: &[u16], ascii: &str) -> bool {
    let bytes = ascii.as_bytes();
    if token.len() != bytes.len() {
        return false;
    }
    token.iter().zip(bytes.iter()).all(|(&u, &b)| u == b as u16)
}

/// Parses `date+Nd` or `date-Nd` clamped to `-36500..=36500` days.
pub fn try_parse_date_offset_token(token: &[u16]) -> Option<i32> {
    if token.len() < 7 || !eq_u16_ascii(&token[..4], "date") {
        return None;
    }
    let sign = token[4];
    if sign != b'+' as u16 && sign != b'-' as u16 {
        return None;
    }
    let last = *token.last()?;
    if last != b'd' as u16 && last != b'D' as u16 {
        return None;
    }
    let digits = &token[5..token.len() - 1];
    if digits.is_empty() || digits.len() > 5 {
        return None;
    }
    let mut val: i32 = 0;
    for &c in digits {
        if !(b'0' as u16..=b'9' as u16).contains(&c) {
            return None;
        }
        val = val * 10 + (c - b'0' as u16) as i32;
        if val > 36500 {
            return None;
        }
    }
    Some(if sign == b'-' as u16 { -val } else { val })
}

pub fn fallback_deterministic_uuid_v4(mut seed: u64) -> String {
    let mut next64 = || -> u64 {
        seed = seed.wrapping_add(0x9E37_79B9_7F4A_7C15);
        let mut z = seed;
        z = (z ^ (z >> 30)).wrapping_mul(0xBF58_476D_1CE4_E5B9);
        z = (z ^ (z >> 27)).wrapping_mul(0x94D0_49BB_1331_11EB);
        z ^ (z >> 31)
    };
    let hi = (next64() & 0xFFFF_FFFF_FFFF_0FFF) | 0x0000_0000_0000_4000;
    let lo = (next64() & 0x3FFF_FFFF_FFFF_FFFF) | 0x8000_0000_0000_0000;
    format!(
        "{:08x}-{:04x}-{:04x}-{:04x}-{:012x}",
        (hi >> 32) as u32,
        ((hi >> 16) & 0xFFFF) as u16,
        (hi & 0xFFFF) as u16,
        ((lo >> 48) & 0xFFFF) as u16,
        lo & 0x0000_FFFF_FFFF_FFFF
    )
}

fn find_close_braces(haystack: &[u16], start: usize) -> Option<usize> {
    if start + 1 >= haystack.len() {
        return None;
    }
    let mut j = start;
    while j + 1 < haystack.len() {
        if haystack[j] == b'}' as u16 && haystack[j + 1] == b'}' as u16 {
            return Some(j);
        }
        j += 1;
    }
    None
}

fn contains_u16_ascii(haystack: &[u16], needle: &str) -> bool {
    let nb = needle.as_bytes();
    if nb.is_empty() || haystack.len() < nb.len() {
        return false;
    }
    haystack.windows(nb.len()).any(|w| {
        w.iter().zip(nb.iter()).all(|(&u, &b)| u == b as u16)
    })
}

pub fn template_uses_clipboard(replacement: &[u16]) -> bool {
    contains_u16_ascii(replacement, "{{clipboard}}")
        || contains_u16_ascii(replacement, "{{clipboard_trim}}")
}

pub fn is_fast_direct_unicode_candidate(expanded: &[u16]) -> bool {
    if expanded.len() > 48 {
        return false;
    }
    expanded.iter().all(|&ch| (0x20..=0x7E).contains(&ch))
}

pub fn expand_template_with_context(
    replacement: &[u16],
    now: LocalDateTime,
    clipboard_text: &[u16],
    user_name: &[u16],
    locale_code: &str,
    max_clipboard_chars: usize,
    mut uuid_gen: Option<&mut dyn FnMut() -> Vec<u16>>,
) -> ExpandedOutput {
    let mut out = Vec::with_capacity(replacement.len().saturating_add(48));
    let mut cursor_pos: Option<usize> = None;
    let base_ts: i64 = if now.unix_seconds != 0 {
        now.unix_seconds
    } else {
        days_from_civil(now.year, now.month, now.day) * 86_400
            + now.hour as i64 * 3_600
            + now.minute as i64 * 60
            + now.second as i64
    };
    let mut uuid_counter: u64 = base_ts as u64;

    let mut i = 0;
    let n = replacement.len();
    while i < n {
        if replacement[i] == b'{' as u16 && i + 1 < n && replacement[i + 1] == b'{' as u16 {
            if let Some(close_pos) = find_close_braces(replacement, i + 2) {
                if close_pos - (i + 2) <= 28 {
                    let token = &replacement[i + 2..close_pos];
                    if eq_u16_ascii(token, "date") {
                        format_date_into(&mut out, now);
                        i = close_pos + 2;
                        continue;
                    }
                    if eq_u16_ascii(token, "date_compact") {
                        format_date_compact_into(&mut out, now);
                        i = close_pos + 2;
                        continue;
                    }
                    if eq_u16_ascii(token, "date_slash") {
                        format_date_slash_into(&mut out, now);
                        i = close_pos + 2;
                        continue;
                    }
                    if eq_u16_ascii(token, "time") {
                        format_time_into(&mut out, now);
                        i = close_pos + 2;
                        continue;
                    }
                    if eq_u16_ascii(token, "time_sec") {
                        format_time_sec_into(&mut out, now);
                        i = close_pos + 2;
                        continue;
                    }
                    if eq_u16_ascii(token, "datetime") {
                        format_datetime_into(&mut out, now);
                        i = close_pos + 2;
                        continue;
                    }
                    if eq_u16_ascii(token, "weekday") {
                        push_str_u16(&mut out, format_localized_weekday(now, locale_code));
                        i = close_pos + 2;
                        continue;
                    }
                    if eq_u16_ascii(token, "clipboard") {
                        out.extend_from_slice(truncate_safe_utf16(clipboard_text, max_clipboard_chars));
                        i = close_pos + 2;
                        continue;
                    }
                    if eq_u16_ascii(token, "clipboard_trim") {
                        let trimmed = trim_whitespace_u16(clipboard_text);
                        out.extend_from_slice(truncate_safe_utf16(trimmed, max_clipboard_chars));
                        i = close_pos + 2;
                        continue;
                    }
                    if eq_u16_ascii(token, "cursor") {
                        if cursor_pos.is_none() {
                            cursor_pos = Some(out.len());
                        }
                        i = close_pos + 2;
                        continue;
                    }
                    if eq_u16_ascii(token, "uuid") {
                        if let Some(gen) = uuid_gen.as_deref_mut() {
                            out.extend_from_slice(&gen());
                        } else {
                            uuid_counter = uuid_counter.wrapping_add(1);
                            push_ascii_str_u16(&mut out, &fallback_deterministic_uuid_v4(uuid_counter));
                        }
                        i = close_pos + 2;
                        continue;
                    }
                    if eq_u16_ascii(token, "timestamp") {
                        push_ascii_str_u16(&mut out, &base_ts.to_string());
                        i = close_pos + 2;
                        continue;
                    }
                    if eq_u16_ascii(token, "user") {
                        out.extend_from_slice(truncate_safe_utf16(user_name, 128));
                        i = close_pos + 2;
                        continue;
                    }
                    if let Some(delta_days) = try_parse_date_offset_token(token) {
                        format_date_into(&mut out, shift_date_by_days(now, delta_days));
                        i = close_pos + 2;
                        continue;
                    }
                }
            }
        }
        out.push(replacement[i]);
        i += 1;
    }

    let move_left_steps = match cursor_pos {
        Some(pos) if pos <= out.len() => count_editor_steps(&out[pos..]),
        _ => 0,
    };
    ExpandedOutput {
        text: out,
        move_left_steps,
    }
}

#[derive(Clone, Debug, Default)]
pub struct TextExpanderMatcher {
    rules: Vec<CompiledRule>,
    buffer: Vec<u16>,
}

impl TextExpanderMatcher {
    pub fn new() -> Self {
        Self::default()
    }

    pub fn clear_rules(&mut self) {
        self.rules.clear();
    }

    pub fn add_rule_utf8(
        &mut self,
        rule_index: u32,
        trigger_utf8: &[u8],
        mode: TriggerMode,
        case_sensitive: bool,
        fullwidth_sensitive: bool,
    ) {
        if trigger_utf8.is_empty() {
            return;
        }
        let trigger_w = utf8_to_utf16(trigger_utf8);
        if trigger_w.is_empty() || trigger_w.len() > MAX_BUFFER_LENGTH {
            return;
        }
        let normalized_trigger_w =
            normalize_rule_utf16(&trigger_w, case_sensitive, fullwidth_sensitive);
        let trigger_steps = count_editor_steps(&trigger_w);
        let requires_word_boundary_before = is_word_char_u16(trigger_w[0]);
        self.rules.push(CompiledRule {
            rule_index,
            mode,
            case_sensitive,
            fullwidth_sensitive,
            trigger_w,
            normalized_trigger_w,
            trigger_steps,
            requires_word_boundary_before,
        });
    }

    pub fn finalize_rules(&mut self) {
        // Rust's slice::sort_by is stable (matches std::stable_sort).
        self.rules.sort_by(|a, b| b.trigger_w.len().cmp(&a.trigger_w.len()));
    }

    pub fn push_char(&mut self, ch: u16) -> Option<MatchHit> {
        if ch == 0 {
            return None;
        }
        if is_delimiter_u16(ch) {
            if let Some(mut hit) = self.match_suffix(TriggerMode::Delimiter, true) {
                hit.erase_count += 1;
                hit.delimiter_char = canonical_delimiter_u16(ch);
                hit.triggered_by_delimiter = true;
                self.buffer.clear();
                return Some(hit);
            }
            self.append_to_buffer(ch);
            if let Some(hit) = self.match_suffix(TriggerMode::Immediate, false) {
                self.buffer.clear();
                return Some(hit);
            }
            return None;
        }

        self.append_to_buffer(ch);
        if let Some(hit) = self.match_suffix(TriggerMode::Immediate, false) {
            self.buffer.clear();
            return Some(hit);
        }
        None
    }

    pub fn backspace(&mut self) {
        let Some(back) = self.buffer.pop() else {
            return;
        };
        if is_low_surrogate(back) {
            if let Some(&prev) = self.buffer.last() {
                if is_high_surrogate(prev) {
                    self.buffer.pop();
                }
            }
        }
    }

    pub fn clear_buffer(&mut self) {
        self.buffer.clear();
    }

    pub fn buffer(&self) -> &[u16] {
        &self.buffer
    }

    pub fn active_rule_count(&self) -> usize {
        self.rules.len()
    }

    fn append_to_buffer(&mut self, ch: u16) {
        self.buffer.push(ch);
        if self.buffer.len() > MAX_BUFFER_LENGTH {
            let mut excess = self.buffer.len() - MAX_BUFFER_LENGTH;
            if excess < self.buffer.len() && is_low_surrogate(self.buffer[excess]) {
                excess += 1;
            }
            let drop_n = excess.min(self.buffer.len());
            self.buffer.drain(0..drop_n);
        }
    }

    fn match_suffix(&self, target_mode: TriggerMode, check_word_boundary: bool) -> Option<MatchHit> {
        let buf_len = self.buffer.len();
        if buf_len == 0 {
            return None;
        }
        for entry in &self.rules {
            if entry.mode != target_mode {
                continue;
            }
            let trig_len = entry.trigger_w.len();
            if trig_len == 0 || buf_len < trig_len {
                continue;
            }
            let start_pos = buf_len - trig_len;
            if check_word_boundary && entry.requires_word_boundary_before && start_pos > 0 {
                if is_word_char_u16(self.buffer[start_pos - 1]) {
                    continue;
                }
            }
            let mut matched = true;
            for i in 0..trig_len {
                let norm = normalize_rule_char(
                    self.buffer[start_pos + i],
                    entry.case_sensitive,
                    entry.fullwidth_sensitive,
                );
                if norm != entry.normalized_trigger_w[i] {
                    matched = false;
                    break;
                }
            }
            if matched {
                return Some(MatchHit {
                    rule_index: entry.rule_index,
                    erase_count: entry.trigger_steps,
                    delimiter_char: 0,
                    triggered_by_delimiter: false,
                });
            }
        }
        None
    }
}
