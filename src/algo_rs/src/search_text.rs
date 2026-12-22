#![forbid(unsafe_code)]
//! Unified search text matching & ordered token-prefix DP engine.
//!
//! 1:1 safe Rust port of `src/search/SearchTextMatcher.h`, reusing
//! `crate::pinyin` as the single source of truth for Hanzi initials
//! (eliminating the duplicated GBK boundary table and `WideCharToMultiByte(936)`).

use crate::pinyin;
use crate::text_expander::utf8_to_utf16;

pub const MAX_BOUNDARY_WORDS: usize = 20;
pub const MAX_BOUNDARY_QUERY_LEN: usize = 48;

#[inline]
pub fn is_combining_diacritic(cp: u32) -> bool {
    (0x0300..=0x036F).contains(&cp)
}

/// Folds ASCII and Latin/European/Turkish/Polish/Vietnamese diacritics to 1..=2
/// lowercase ASCII bytes, returning `(len, is_upper)`.
pub fn fold_latin_char_to_ascii(cp: u32) -> ([u8; 2], usize, bool) {
    let mut out = [0u8; 2];
    let mut is_upper = false;

    if (b'A' as u32..=b'Z' as u32).contains(&cp) {
        out[0] = (cp - b'A' as u32) as u8 + b'a';
        return (out, 1, true);
    }
    if (b'a' as u32..=b'z' as u32).contains(&cp) {
        out[0] = cp as u8;
        return (out, 1, false);
    }
    if (0xFF21..=0xFF3A).contains(&cp) {
        out[0] = (cp - 0xFF21) as u8 + b'a';
        return (out, 1, true);
    }
    if (0xFF41..=0xFF5A).contains(&cp) {
        out[0] = (cp - 0xFF41) as u8 + b'a';
        return (out, 1, false);
    }
    if cp < 0x00C0 {
        return (out, 0, false);
    }
    if cp == 0x00DF {
        return ([b's', b's'], 2, false);
    }
    if cp == 0x1E9E {
        return ([b's', b's'], 2, true);
    }
    if cp <= 0x00FF {
        if cp == 0x00D7 || cp == 0x00F7 {
            return (out, 0, false);
        }
        if cp <= 0x00DE {
            is_upper = true;
        }
        let ch = match cp {
            0x00C0..=0x00C5 | 0x00E0..=0x00E5 => b'a',
            0x00C7 | 0x00E7 => b'c',
            0x00C8..=0x00CB | 0x00E8..=0x00EB => b'e',
            0x00CC..=0x00CF | 0x00EC..=0x00EF => b'i',
            0x00D0 | 0x00F0 => b'd',
            0x00D1 | 0x00F1 => b'n',
            0x00D2..=0x00D6 | 0x00D8 | 0x00F2..=0x00F6 | 0x00F8 => b'o',
            0x00D9..=0x00DC | 0x00F9..=0x00FC => b'u',
            0x00DD | 0x00FD | 0x00FF => b'y',
            _ => return (out, 0, false),
        };
        out[0] = ch;
        return (out, 1, is_upper);
    }
    if cp <= 0x017F {
        if cp <= 0x0137 {
            is_upper = (cp & 1) == 0;
        } else if (0x0139..=0x0148).contains(&cp) {
            is_upper = (cp & 1) == 1;
        } else if (0x014A..=0x0177).contains(&cp) {
            is_upper = (cp & 1) == 0;
        } else if cp == 0x0178 {
            is_upper = true;
        } else if (0x0179..=0x017E).contains(&cp) {
            is_upper = (cp & 1) == 1;
        }
        let ch = if cp <= 0x0105 {
            b'a'
        } else if cp <= 0x010D {
            b'c'
        } else if cp <= 0x0111 {
            b'd'
        } else if cp <= 0x011B {
            b'e'
        } else if cp <= 0x0123 {
            b'g'
        } else if cp <= 0x0127 {
            b'h'
        } else if cp <= 0x0131 {
            b'i'
        } else if cp == 0x0134 || cp == 0x0135 {
            b'j'
        } else if cp == 0x0136 || cp == 0x0137 {
            b'k'
        } else if (0x0139..=0x0142).contains(&cp) {
            b'l'
        } else if (0x0143..=0x0148).contains(&cp) {
            b'n'
        } else if (0x014C..=0x0151).contains(&cp) {
            b'o'
        } else if (0x0154..=0x0159).contains(&cp) {
            b'r'
        } else if (0x015A..=0x0161).contains(&cp) {
            b's'
        } else if (0x0162..=0x0167).contains(&cp) {
            b't'
        } else if (0x0168..=0x0173).contains(&cp) {
            b'u'
        } else if cp == 0x0174 || cp == 0x0175 {
            b'w'
        } else if (0x0176..=0x0178).contains(&cp) {
            b'y'
        } else if (0x0179..=0x017E).contains(&cp) {
            b'z'
        } else {
            return (out, 0, false);
        };
        out[0] = ch;
        return (out, 1, is_upper);
    }
    if cp <= 0x024F {
        let (u, ch) = match cp {
            0x01A0 => (true, b'o'),
            0x01A1 => (false, b'o'),
            0x01AF => (true, b'u'),
            0x01B0 => (false, b'u'),
            0x01CD => (true, b'a'),
            0x01CE => (false, b'a'),
            0x01CF => (true, b'i'),
            0x01D0 => (false, b'i'),
            0x01D1 => (true, b'o'),
            0x01D2 => (false, b'o'),
            0x0218 => (true, b's'),
            0x0219 => (false, b's'),
            0x021A => (true, b't'),
            0x021B => (false, b't'),
            0x01D3..=0x01DC => ((cp & 1) == 1, b'u'),
            _ => return (out, 0, false),
        };
        out[0] = ch;
        return (out, 1, u);
    }
    if (0x1EA0..=0x1EF9).contains(&cp) {
        is_upper = (cp & 1) == 0;
        let ch = if cp <= 0x1EB7 {
            b'a'
        } else if cp <= 0x1EC7 {
            b'e'
        } else if cp <= 0x1ECB {
            b'i'
        } else if cp <= 0x1EE3 {
            b'o'
        } else if cp <= 0x1EF1 {
            b'u'
        } else {
            b'y'
        };
        out[0] = ch;
        return (out, 1, is_upper);
    }
    (out, 0, false)
}

fn append_bmp_cp_utf8(out: &mut Vec<u8>, cp: u32) {
    if cp < 0x80 {
        out.push(cp as u8);
    } else if cp < 0x800 {
        out.push((0xC0 | (cp >> 6)) as u8);
        out.push((0x80 | (cp & 0x3F)) as u8);
    } else {
        out.push((0xE0 | (cp >> 12)) as u8);
        out.push((0x80 | ((cp >> 6) & 0x3F)) as u8);
        out.push((0x80 | (cp & 0x3F)) as u8);
    }
}

pub fn compact_alpha_num_lower(text: &[u8]) -> Vec<u8> {
    if text.iter().all(|&b| b < 0x80) {
        let mut out = Vec::with_capacity(text.len());
        for &b in text {
            if (b'A'..=b'Z').contains(&b) {
                out.push(b - b'A' + b'a');
            } else if (b'a'..=b'z').contains(&b) || (b'0'..=b'9').contains(&b) {
                out.push(b);
            }
        }
        return out;
    }

    let wide = utf8_to_utf16(text);
    let mut out = Vec::with_capacity(text.len());
    for &w in &wide {
        let cp = w as u32;
        if is_combining_diacritic(cp) {
            continue;
        }
        let (folded, len, _) = fold_latin_char_to_ascii(cp);
        if len > 0 {
            out.extend_from_slice(&folded[..len]);
            continue;
        }
        if (b'0' as u32..=b'9' as u32).contains(&cp) {
            out.push(cp as u8);
        } else if cp >= 0x80 && cp != 0x00A0 && cp != 0x3000 {
            let norm = if (0x0410..=0x042F).contains(&cp) {
                cp + 0x20
            } else if cp == 0x0401 {
                0x0451
            } else {
                cp
            };
            append_bmp_cp_utf8(&mut out, norm);
        }
    }
    out
}

/// Brand/Level-2 Hanzi initial overrides plus unified `crate::pinyin` lookup.
pub fn hanzi_pinyin_initial(wch: u16) -> u8 {
    if !(0x4E00..=0x9FFF).contains(&wch) {
        return 0;
    }
    const OVERRIDES: &[(char, u8)] = &[
        ('哔', b'b'), ('哩', b'l'), ('啰', b'l'), ('喵', b'm'), ('咔', b'k'),
        ('哒', b'd'), ('咚', b'd'), ('呗', b'b'), ('兮', b'x'), ('沐', b'm'),
        ('炫', b'x'), ('睿', b'r'), ('麒', b'q'), ('麟', b'l'), ('鲲', b'k'),
        ('鹏', b'p'), ('鸿', b'h'), ('蒙', b'm'), ('讯', b'x'), ('钉', b'd'),
        ('掘', b'j'), ('酷', b'k'), ('狗', b'g'), ('搜', b's'), ('夸', b'k'),
        ('克', b'k'),
    ];
    if let Some(c) = char::from_u32(wch as u32) {
        for &(och, init) in OVERRIDES {
            if och == c {
                return init;
            }
        }
    }
    if let Some(py) = pinyin::lookup_syllable_bytes(wch) {
        if let Some(&b0) = py.first() {
            return b0;
        }
    }
    0
}

#[derive(Clone, Copy, PartialEq, Eq)]
enum CharKind {
    None,
    Upper,
    Lower,
    Digit,
}

pub fn extract_boundary_words_lower(utf8_name: &[u8]) -> Vec<Vec<u8>> {
    let mut words: Vec<Vec<u8>> = Vec::new();
    if utf8_name.is_empty() {
        return words;
    }
    let wide = utf8_to_utf16(utf8_name);
    words.reserve(8);

    let mut cur: Vec<u8> = Vec::new();
    let mut prev_kind = CharKind::None;

    let flush_cur = |cur: &mut Vec<u8>, prev: &mut CharKind, words: &mut Vec<Vec<u8>>| {
        if !cur.is_empty() && words.len() < MAX_BOUNDARY_WORDS {
            words.push(std::mem::take(cur));
        } else {
            cur.clear();
        }
        *prev = CharKind::None;
    };

    let next_kind = |from: usize| -> CharKind {
        for &c in &wide[from..] {
            let cp = c as u32;
            if is_combining_diacritic(cp) {
                continue;
            }
            let (_, len, up) = fold_latin_char_to_ascii(cp);
            if len > 0 {
                return if up { CharKind::Upper } else { CharKind::Lower };
            }
            if (b'0' as u32..=b'9' as u32).contains(&cp) {
                return CharKind::Digit;
            }
            return CharKind::None;
        }
        CharKind::None
    };

    for i in 0..wide.len() {
        if words.len() >= MAX_BOUNDARY_WORDS {
            break;
        }
        let ch = wide[i];
        let cp = ch as u32;
        if is_combining_diacritic(cp) {
            continue;
        }
        let (folded, len, is_upper) = fold_latin_char_to_ascii(cp);
        if len > 0 {
            if is_upper {
                let nk = next_kind(i + 1);
                if !cur.is_empty()
                    && (prev_kind == CharKind::Lower
                        || prev_kind == CharKind::Digit
                        || (prev_kind == CharKind::Upper && nk == CharKind::Lower))
                {
                    flush_cur(&mut cur, &mut prev_kind, &mut words);
                }
                cur.extend_from_slice(&folded[..len]);
                prev_kind = CharKind::Upper;
            } else {
                if !cur.is_empty() && prev_kind == CharKind::Digit {
                    flush_cur(&mut cur, &mut prev_kind, &mut words);
                }
                cur.extend_from_slice(&folded[..len]);
                prev_kind = CharKind::Lower;
            }
        } else if (b'0' as u16..=b'9' as u16).contains(&ch) {
            if !cur.is_empty() && (prev_kind == CharKind::Upper || prev_kind == CharKind::Lower) {
                flush_cur(&mut cur, &mut prev_kind, &mut words);
            }
            cur.push(ch as u8);
            prev_kind = CharKind::Digit;
        } else if (0x4E00..=0x9FFF).contains(&ch) {
            flush_cur(&mut cur, &mut prev_kind, &mut words);
            let py = hanzi_pinyin_initial(ch);
            if py != 0 && words.len() < MAX_BOUNDARY_WORDS {
                words.push(vec![py]);
            }
        } else {
            flush_cur(&mut cur, &mut prev_kind, &mut words);
        }
    }
    flush_cur(&mut cur, &mut prev_kind, &mut words);
    words
}

#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
#[repr(C)]
pub struct WordBoundaryMatch {
    pub matched: u8,
    pub from_first_word: u8,
    pub contiguous: u8,
    pub covers_all_words: u8,
    pub full_last_word: u8,
    pub matched_words: u8,
    pub skipped_words: u8,
}

#[derive(Clone, Copy)]
struct DpCell {
    ok: bool,
    from_first: bool,
    full_last: bool,
    skipped: u8,
    matched: u8,
    last_word_idx: u8,
}

impl Default for DpCell {
    fn default() -> Self {
        Self {
            ok: false,
            from_first: false,
            full_last: false,
            skipped: 255,
            matched: 0,
            last_word_idx: 255,
        }
    }
}

fn is_better_cell(cand: DpCell, cur: DpCell) -> bool {
    if !cur.ok {
        return true;
    }
    let cand_contig = cand.skipped == 0;
    let cur_contig = cur.skipped == 0;
    if cand_contig != cur_contig {
        return cand_contig;
    }
    if cand.from_first != cur.from_first {
        return cand.from_first;
    }
    if cand.skipped != cur.skipped {
        return cand.skipped < cur.skipped;
    }
    if cand.full_last != cur.full_last {
        return cand.full_last;
    }
    if cand.matched != cur.matched {
        return cand.matched < cur.matched;
    }
    cand.last_word_idx < cur.last_word_idx
}

pub fn match_word_boundary_prefix(words: &[&[u8]], query: &[u8]) -> WordBoundaryMatch {
    let w_count = words.len().min(MAX_BOUNDARY_WORDS);
    let q_len = query.len();
    if w_count == 0 || q_len < 2 || q_len > MAX_BOUNDARY_QUERY_LEN || query.iter().any(|&b| b >= 0x80) {
        return WordBoundaryMatch::default();
    }

    let mut dp = [DpCell::default(); MAX_BOUNDARY_QUERY_LEN + 1];
    let mut next_dp = [DpCell::default(); MAX_BOUNDARY_QUERY_LEN + 1];

    for (wi, &word) in words.iter().take(w_count).enumerate() {
        if word.is_empty() {
            continue;
        }
        next_dp.copy_from_slice(&dp);

        // 1. Start at current word `wi`
        {
            let max_l = word.len().min(q_len);
            let mut lcp = 0;
            while lcp < max_l && word[lcp] == query[lcp] {
                lcp += 1;
            }
            for len in 1..=lcp {
                let cand = DpCell {
                    ok: true,
                    from_first: wi == 0,
                    full_last: len == word.len(),
                    skipped: 0,
                    matched: 1,
                    last_word_idx: wi as u8,
                };
                if is_better_cell(cand, next_dp[len]) {
                    next_dp[len] = cand;
                }
            }
        }

        // 2. Extend existing prefix states `dp[q]`
        for q in 1..q_len {
            let prev = dp[q];
            if !prev.ok {
                continue;
            }
            let gap = (wi - prev.last_word_idx as usize - 1) as i32;
            let total_skipped = (prev.skipped as i32 + gap).min(250) as u8;
            if (q_len <= 2 && total_skipped > 0) || total_skipped > 2 {
                continue;
            }
            let max_l = word.len().min(q_len - q);
            let mut lcp = 0;
            while lcp < max_l && word[lcp] == query[q + lcp] {
                lcp += 1;
            }
            for len in 1..=lcp {
                let cand = DpCell {
                    ok: true,
                    from_first: prev.from_first,
                    full_last: len == word.len(),
                    skipped: total_skipped,
                    matched: prev.matched.saturating_add(1),
                    last_word_idx: wi as u8,
                };
                if is_better_cell(cand, next_dp[q + len]) {
                    next_dp[q + len] = cand;
                }
            }
        }

        dp.copy_from_slice(&next_dp);
    }

    let fin = dp[q_len];
    if !fin.ok {
        return WordBoundaryMatch::default();
    }
    WordBoundaryMatch {
        matched: 1,
        from_first_word: if fin.from_first { 1 } else { 0 },
        contiguous: if fin.skipped == 0 { 1 } else { 0 },
        covers_all_words: if fin.from_first && fin.skipped == 0 && fin.matched as usize == w_count {
            1
        } else {
            0
        },
        full_last_word: if fin.full_last { 1 } else { 0 },
        matched_words: fin.matched,
        skipped_words: fin.skipped,
    }
}
