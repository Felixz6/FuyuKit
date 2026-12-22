#![forbid(unsafe_code)]
//! Unified Unicode BMP CJK Pinyin lookup engine (single source of truth).
//!
//! Zero heap allocations for single-code-unit lookups (`lookup_syllable_cstr` returns
//! a `'static` NUL-terminated ASCII byte slice safe to expose directly across C ABI).

use crate::pinyin_data::{PINYIN_SYLLABLES_CSTR, UNICODE_PINYIN_TABLE};

#[inline]
pub fn ascii_lower_u16(ch: u16) -> u16 {
    if ch >= b'A' as u16 && ch <= b'Z' as u16 {
        ch + (b'a' as u16 - b'A' as u16)
    } else {
        ch
    }
}

#[inline]
pub fn ascii_lower_u8(ch: u16) -> u8 {
    if ch >= b'A' as u16 && ch <= b'Z' as u16 {
        (ch - b'A' as u16) as u8 + b'a'
    } else {
        (ch & 0x7F) as u8
    }
}

#[inline]
pub fn is_high_surrogate(ch: u16) -> bool {
    (0xD800..=0xDBFF).contains(&ch)
}

#[inline]
pub fn is_low_surrogate(ch: u16) -> bool {
    (0xDC00..=0xDFFF).contains(&ch)
}

/// Returns the `'static` NUL-terminated ASCII syllable bytes (e.g. `b"wei\0"`)
/// for a BMP CJK code unit, or `None` if absent.
#[inline]
pub fn lookup_syllable_cstr(ch: u16) -> Option<&'static [u8]> {
    if ch <= 0x7F || UNICODE_PINYIN_TABLE.is_empty() {
        return None;
    }
    let first = UNICODE_PINYIN_TABLE[0].0;
    let last = UNICODE_PINYIN_TABLE[UNICODE_PINYIN_TABLE.len() - 1].0;
    if ch < first || ch > last {
        return None;
    }
    let idx = UNICODE_PINYIN_TABLE.binary_search_by_key(&ch, |&(u, _)| u).ok()?;
    let sid = UNICODE_PINYIN_TABLE[idx].1 as usize;
    PINYIN_SYLLABLES_CSTR.get(sid).copied()
}

/// Returns the ASCII syllable bytes WITHOUT trailing NUL terminator.
#[inline]
pub fn lookup_syllable_bytes(ch: u16) -> Option<&'static [u8]> {
    let with_nul = lookup_syllable_cstr(ch)?;
    Some(&with_nul[..with_nul.len().saturating_sub(1)])
}

#[inline]
pub fn get_first_letter_u16(ch: u16) -> u16 {
    if ch <= 0x7F {
        return ascii_lower_u16(ch);
    }
    if let Some(py) = lookup_syllable_bytes(ch) {
        if let Some(&b0) = py.first() {
            return b0 as u16;
        }
    }
    ch
}

#[inline]
pub fn fold_non_ascii_bmp_char(ch: u16) -> u16 {
    if (0xFF21..=0xFF3A).contains(&ch) {
        return ch + 0x20;
    }
    if let Some(c) = char::from_u32(ch as u32) {
        let mut it = c.to_lowercase();
        if let (Some(lower), None) = (it.next(), it.next()) {
            let lv = lower as u32;
            if lv <= 0xFFFF {
                return lv as u16;
            }
        }
    }
    ch
}

/// Builds normalized pinyin initials (and optionally full pinyin) in a single pass.
/// Matches `PinyinEngine::BuildNormalizedPinyin` / `BuildNormalizedInitials` 1:1.
pub fn build_normalized_both(text: &[u16], out_initials: &mut Vec<u16>, out_full: &mut Vec<u16>) {
    out_initials.clear();
    out_full.clear();
    if text.is_empty() {
        return;
    }
    out_initials.reserve(text.len());
    out_full.reserve(text.len().saturating_mul(4));

    let mut i = 0;
    while i < text.len() {
        let ch = text[i];
        if ch <= 0x7F {
            let low = ascii_lower_u16(ch);
            out_initials.push(low);
            out_full.push(low);
            i += 1;
            continue;
        }
        if is_high_surrogate(ch) && i + 1 < text.len() && is_low_surrogate(text[i + 1]) {
            let lo = text[i + 1];
            out_initials.push(ch);
            out_initials.push(lo);
            out_full.push(ch);
            out_full.push(lo);
            i += 2;
            continue;
        }
        if let Some(py) = lookup_syllable_bytes(ch) {
            if let Some(&b0) = py.first() {
                out_initials.push(b0 as u16);
                for &b in py {
                    out_full.push(b as u16);
                }
                i += 1;
                continue;
            }
        }
        let folded = fold_non_ascii_bmp_char(ch);
        out_initials.push(folded);
        out_full.push(folded);
        i += 1;
    }
}

pub fn build_normalized_initials(text: &[u16], out_initials: &mut Vec<u16>) {
    out_initials.clear();
    if text.is_empty() {
        return;
    }
    out_initials.reserve(text.len());

    let mut i = 0;
    while i < text.len() {
        let ch = text[i];
        if ch <= 0x7F {
            out_initials.push(ascii_lower_u16(ch));
            i += 1;
            continue;
        }
        if is_high_surrogate(ch) && i + 1 < text.len() && is_low_surrogate(text[i + 1]) {
            out_initials.push(ch);
            out_initials.push(text[i + 1]);
            i += 2;
            continue;
        }
        if let Some(py) = lookup_syllable_bytes(ch) {
            if let Some(&b0) = py.first() {
                out_initials.push(b0 as u16);
                i += 1;
                continue;
            }
        }
        out_initials.push(fold_non_ascii_bmp_char(ch));
        i += 1;
    }
}

pub fn build_normalized_full(text: &[u16], out_full: &mut Vec<u16>) {
    out_full.clear();
    if text.is_empty() {
        return;
    }
    out_full.reserve(text.len().saturating_mul(4));

    let mut i = 0;
    while i < text.len() {
        let ch = text[i];
        if ch <= 0x7F {
            out_full.push(ascii_lower_u16(ch));
            i += 1;
            continue;
        }
        if is_high_surrogate(ch) && i + 1 < text.len() && is_low_surrogate(text[i + 1]) {
            out_full.push(ch);
            out_full.push(text[i + 1]);
            i += 2;
            continue;
        }
        if let Some(py) = lookup_syllable_bytes(ch) {
            if !py.is_empty() {
                for &b in py {
                    out_full.push(b as u16);
                }
                i += 1;
                continue;
            }
        }
        out_full.push(fold_non_ascii_bmp_char(ch));
        i += 1;
    }
}

/// Raw `GetInitials`: non-CJK characters remain untouched (no `towlower`).
pub fn get_initials_raw(text: &[u16], out: &mut Vec<u16>) {
    out.clear();
    out.reserve(text.len());
    let mut i = 0;
    while i < text.len() {
        let ch = text[i];
        if is_high_surrogate(ch) && i + 1 < text.len() && is_low_surrogate(text[i + 1]) {
            out.push(ch);
            out.push(text[i + 1]);
            i += 2;
            continue;
        }
        out.push(get_first_letter_u16(ch));
        i += 1;
    }
}

/// Raw `GetFullPinyin`: non-CJK characters remain untouched (no `towlower`).
pub fn get_full_pinyin_raw(text: &[u16], out: &mut Vec<u16>) {
    out.clear();
    out.reserve(text.len().saturating_mul(4));
    let mut i = 0;
    while i < text.len() {
        let ch = text[i];
        if is_high_surrogate(ch) && i + 1 < text.len() && is_low_surrogate(text[i + 1]) {
            out.push(ch);
            out.push(text[i + 1]);
            i += 2;
            continue;
        }
        if ch <= 0x7F {
            out.push(ascii_lower_u16(ch));
            i += 1;
            continue;
        }
        if let Some(py) = lookup_syllable_bytes(ch) {
            for &b in py {
                out.push(b as u16);
            }
        } else {
            out.push(ch);
        }
        i += 1;
    }
}
