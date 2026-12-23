#![forbid(unsafe_code)]

//! Memory-safe pure-Rust PDF text extractor replacing `PdfExtractor.cpp` internals.
//! Uses `inflate` (`miniz_oxide`) for FlateDecode decompression with strict bomb caps.

use std::collections::{HashMap, HashSet};

use crate::inflate::{inflate_raw_bounded, inflate_zlib_bounded};
use crate::reader::find_bytes;

pub const MAX_SINGLE_STREAM_DECOMPRESSED_BYTES: usize = 16 * 1024 * 1024;
pub const MAX_TOTAL_PDF_DECOMPRESSED_BYTES: usize = 48 * 1024 * 1024;
pub const MAX_PDF_EXTRACTED_CHARS: usize = 15 * 1024 * 1024;
const MAX_BF_RANGE_SPAN: u32 = 65_536;

#[inline]
fn is_ws(b: u8) -> bool {
    matches!(b, 0x00 | 0x09 | 0x0A | 0x0C | 0x0D | 0x20)
}

#[inline]
fn is_delim(b: u8) -> bool {
    matches!(b, b'(' | b')' | b'<' | b'>' | b'[' | b']' | b'{' | b'}' | b'/' | b'%')
}

#[inline]
fn is_boundary(src: &[u8], idx: usize) -> bool {
    src.get(idx).map_or(true, |&b| is_ws(b) || is_delim(b))
}

fn has_name_token(src: &[u8], token: &[u8]) -> bool {
    let mut from = 0usize;
    while let Some(pos) = find_bytes(src, token, from) {
        if is_boundary(src, pos.saturating_add(token.len())) {
            return true;
        }
        from = pos.saturating_add(token.len());
    }
    false
}

fn hex_nibble(b: u8) -> Option<u8> {
    match b {
        b'0'..=b'9' => Some(b - b'0'),
        b'a'..=b'f' => Some(b - b'a' + 10),
        b'A'..=b'F' => Some(b - b'A' + 10),
        _ => None,
    }
}

fn decode_hex_bytes(hex: &[u8]) -> Vec<u8> {
    let mut out = Vec::with_capacity(hex.len().div_ceil(2));
    let mut high: Option<u8> = None;
    for &b in hex {
        if let Some(nib) = hex_nibble(b) {
            if let Some(hi) = high.take() {
                out.push((hi << 4) | nib);
            } else {
                high = Some(nib);
            }
        }
    }
    if let Some(hi) = high {
        out.push(hi << 4);
    }
    out
}

fn decode_utf16be_pdf(bytes: &[u8]) -> String {
    let data = bytes.strip_prefix(&[0xFE, 0xFF]).unwrap_or(bytes);
    if data.len() == 1 {
        return char::from_u32(data[0] as u32)
            .map(|c| c.to_string())
            .unwrap_or_default();
    }
    let mut units = Vec::with_capacity(data.len() / 2);
    for pair in data.chunks_exact(2) {
        units.push(u16::from_be_bytes([pair[0], pair[1]]));
    }
    String::from_utf16_lossy(&units)
}

fn increment_last_char(s: &str, delta: u32) -> String {
    if delta == 0 {
        return s.to_string();
    }
    let mut chars: Vec<char> = s.chars().collect();
    if let Some(last) = chars.last_mut() {
        if let Some(next_cp) = (*last as u32).checked_add(delta) {
            if let Some(c) = char::from_u32(next_cp) {
                *last = c;
            }
        }
    }
    chars.into_iter().collect()
}

#[derive(Default)]
struct PdfCMap {
    codes: HashMap<Vec<u8>, String>,
    code_lens: Vec<usize>,
}

impl PdfCMap {
    fn is_empty(&self) -> bool {
        self.codes.is_empty()
    }

    fn insert(&mut self, code: Vec<u8>, mapped: String) {
        if code.is_empty() || code.len() > 4 || mapped.is_empty() {
            return;
        }
        if !self.code_lens.contains(&code.len()) {
            self.code_lens.push(code.len());
            self.code_lens.sort_unstable_by(|a, b| b.cmp(a));
        }
        self.codes.insert(code, mapped);
    }

    fn merge_from(&mut self, other: &PdfCMap) {
        for (k, v) in &other.codes {
            if !self.codes.contains_key(k) {
                self.insert(k.clone(), v.clone());
            }
        }
    }

    fn decode_bytes(&self, raw: &[u8]) -> Option<String> {
        if self.codes.is_empty() || raw.is_empty() {
            return None;
        }
        let mut out = String::new();
        let mut pos = 0usize;
        let mut any_hit = false;
        while pos < raw.len() {
            let mut matched = false;
            for &clen in &self.code_lens {
                if let Some(slice) = raw.get(pos..pos.saturating_add(clen)) {
                    if let Some(mapped) = self.codes.get(slice) {
                        out.push_str(mapped);
                        pos += clen;
                        any_hit = true;
                        matched = true;
                        break;
                    }
                }
            }
            if !matched {
                let b = raw[pos];
                if (0x20..=0x7E).contains(&b) {
                    out.push(b as char);
                }
                pos += 1;
            }
        }
        any_hit.then_some(out)
    }
}

fn read_next_hex_token(text: &[u8], pos: &mut usize) -> Option<Vec<u8>> {
    while *pos < text.len() {
        let b = text[*pos];
        if b == b'%' {
            while *pos < text.len() && text[*pos] != b'\n' && text[*pos] != b'\r' {
                *pos += 1;
            }
            continue;
        }
        if b == b'<' && text.get(*pos + 1).copied() != Some(b'<') {
            let close = find_bytes(text, b">", *pos + 1)?;
            let decoded = decode_hex_bytes(&text[*pos + 1..close]);
            *pos = close + 1;
            return Some(decoded);
        }
        *pos += 1;
    }
    None
}

fn parse_to_unicode_cmap(cmap_bytes: &[u8], is_cancelled: &mut dyn FnMut() -> bool) -> PdfCMap {
    let mut cmap = PdfCMap::default();
    let mut iter = 0usize;

    // 1. beginbfchar ... endbfchar
    let mut search = 0usize;
    while let Some(bs) = find_bytes(cmap_bytes, b"beginbfchar", search) {
        iter = iter.wrapping_add(1);
        if (iter & 0x3FF) == 0 && is_cancelled() {
            return PdfCMap::default();
        }
        let Some(be) = find_bytes(cmap_bytes, b"endbfchar", bs + 11) else {
            break;
        };
        let body = &cmap_bytes[bs + 11..be];
        let mut cursor = 0usize;
        while let Some(src) = read_next_hex_token(body, &mut cursor) {
            iter = iter.wrapping_add(1);
            if (iter & 0xFFF) == 0 && is_cancelled() {
                return PdfCMap::default();
            }
            let Some(dst) = read_next_hex_token(body, &mut cursor) else {
                break;
            };
            cmap.insert(src, decode_utf16be_pdf(&dst));
        }
        search = be + 9;
    }

    // 2. beginbfrange ... endbfrange
    search = 0;
    while let Some(bs) = find_bytes(cmap_bytes, b"beginbfrange", search) {
        iter = iter.wrapping_add(1);
        if (iter & 0x3FF) == 0 && is_cancelled() {
            return PdfCMap::default();
        }
        let Some(be) = find_bytes(cmap_bytes, b"endbfrange", bs + 12) else {
            break;
        };
        let body = &cmap_bytes[bs + 12..be];
        let mut cursor = 0usize;
        while let Some(start_b) = read_next_hex_token(body, &mut cursor) {
            iter = iter.wrapping_add(1);
            if (iter & 0xFFF) == 0 && is_cancelled() {
                return PdfCMap::default();
            }
            let Some(end_b) = read_next_hex_token(body, &mut cursor) else {
                break;
            };
            if start_b.is_empty() || start_b.len() != end_b.len() || start_b.len() > 4 {
                continue;
            }
            let mut start_code = 0u64;
            let mut end_code = 0u64;
            for i in 0..start_b.len() {
                start_code = (start_code << 8) | (start_b[i] as u64);
                end_code = (end_code << 8) | (end_b[i] as u64);
            }
            if end_code < start_code {
                continue;
            }
            let count = (end_code - start_code + 1).min(MAX_BF_RANGE_SPAN as u64) as u32;
            while cursor < body.len() && is_ws(body[cursor]) {
                cursor += 1;
            }
            let Some(&ch) = body.get(cursor) else {
                break;
            };
            if ch == b'[' {
                cursor += 1;
                for off in 0..count {
                    while cursor < body.len() && is_ws(body[cursor]) {
                        cursor += 1;
                    }
                    if cursor >= body.len() || body[cursor] == b']' {
                        break;
                    }
                    let Some(item_dst) = read_next_hex_token(body, &mut cursor) else {
                        break;
                    };
                    let cur_code = start_code + off as u64;
                    let mut code_vec = vec![0u8; start_b.len()];
                    for bi in 0..start_b.len() {
                        let shift = (start_b.len() - 1 - bi) * 8;
                        code_vec[bi] = ((cur_code >> shift) & 0xFF) as u8;
                    }
                    cmap.insert(code_vec, decode_utf16be_pdf(&item_dst));
                }
                while cursor < body.len() && body[cursor] != b']' {
                    cursor += 1;
                }
                if cursor < body.len() && body[cursor] == b']' {
                    cursor += 1;
                }
            } else {
                let Some(base_dst) = read_next_hex_token(body, &mut cursor) else {
                    break;
                };
                let base_str = decode_utf16be_pdf(&base_dst);
                if base_str.is_empty() {
                    continue;
                }
                for off in 0..count {
                    let cur_code = start_code + off as u64;
                    let mut code_vec = vec![0u8; start_b.len()];
                    for bi in 0..start_b.len() {
                        let shift = (start_b.len() - 1 - bi) * 8;
                        code_vec[bi] = ((cur_code >> shift) & 0xFF) as u8;
                    }
                    cmap.insert(code_vec, increment_last_char(&base_str, off));
                }
            }
        }
        search = be + 10;
    }

    cmap
}

#[inline]
fn paeth(a: i32, b: i32, c: i32) -> u8 {
    let p = a + b - c;
    let pa = (p - a).abs();
    let pb = (p - b).abs();
    let pc = (p - c).abs();
    if pa <= pb && pa <= pc {
        a as u8
    } else if pb <= pc {
        b as u8
    } else {
        c as u8
    }
}

fn undo_png_predictor(raw: Vec<u8>, columns: i32, colors: i32, bpc: i32) -> Vec<u8> {
    let cols = if columns <= 0 { 1 } else { columns as u64 };
    let clrs = if colors <= 0 { 1 } else { colors as u64 };
    let bits = if bpc <= 0 { 8 } else { bpc as u64 };
    if cols > (1024 * 1024) || clrs > 64 || bits > 32 {
        return raw;
    }
    let bpp = ((clrs * bits + 7) / 8).max(1) as usize;
    let row_bytes_64 = (cols.saturating_mul(clrs).saturating_mul(bits).saturating_add(7)) / 8;
    if row_bytes_64 == 0 || row_bytes_64 > 1024 * 1024 {
        return raw;
    }
    let row_bytes = row_bytes_64 as usize;
    let stride = row_bytes.saturating_add(1);
    if raw.len() < stride {
        return raw;
    }
    let num_rows = raw.len() / stride;
    let mut decoded = Vec::with_capacity(num_rows.saturating_mul(row_bytes));
    let mut prev_row = vec![0u8; row_bytes];
    let mut cur_row = vec![0u8; row_bytes];

    for r in 0..num_rows {
        let src = &raw[r * stride..(r + 1) * stride];
        let filter = src[0];
        let row_in = &src[1..];
        for x in 0..row_bytes {
            let left = if x >= bpp { cur_row[x - bpp] } else { 0 };
            let up = prev_row[x];
            let up_left = if x >= bpp { prev_row[x - bpp] } else { 0 };
            cur_row[x] = match filter {
                0 => row_in[x],
                1 => row_in[x].wrapping_add(left),
                2 => row_in[x].wrapping_add(up),
                3 => row_in[x].wrapping_add(((left as u16 + up as u16) / 2) as u8),
                4 => row_in[x].wrapping_add(paeth(left as i32, up as i32, up_left as i32)),
                _ => return raw,
            };
        }
        decoded.extend_from_slice(&cur_row);
        std::mem::swap(&mut prev_row, &mut cur_row);
    }
    decoded
}

fn parse_dict_int_value(dict: &[u8], key: &[u8], default_val: i32) -> i32 {
    let mut from = 0usize;
    let mut found = None;
    while let Some(cand) = find_bytes(dict, key, from) {
        if is_boundary(dict, cand.saturating_add(key.len())) {
            found = Some(cand);
            break;
        }
        from = cand.saturating_add(key.len());
    }
    let Some(pos) = found else {
        return default_val;
    };
    let mut i = pos.saturating_add(key.len());
    while i < dict.len() && is_ws(dict[i]) {
        i += 1;
    }
    let Some(&first) = dict.get(i) else {
        return default_val;
    };
    let mut sign = 1i64;
    if first == b'-' {
        sign = -1;
        i += 1;
    } else if !first.is_ascii_digit() {
        return default_val;
    }
    let mut val = 0i64;
    let mut any = false;
    while let Some(&b) = dict.get(i) {
        if !b.is_ascii_digit() {
            break;
        }
        any = true;
        val = val.saturating_mul(10).saturating_add((b - b'0') as i64);
        if val > 0x7FFF_FFFF {
            return default_val;
        }
        i += 1;
    }
    if !any {
        return default_val;
    }
    // Reject indirect object reference `N G R`.
    let mut after = i;
    while after < dict.len() && is_ws(dict[after]) {
        after += 1;
    }
    if dict.get(after).is_some_and(u8::is_ascii_digit) {
        while dict.get(after).is_some_and(u8::is_ascii_digit) {
            after += 1;
        }
        while after < dict.len() && is_ws(dict[after]) {
            after += 1;
        }
        if dict.get(after).copied() == Some(b'R') && is_boundary(dict, after + 1) {
            return default_val;
        }
    }
    (val * sign) as i32
}

fn parse_preceding_object_id(before: &[u8]) -> u32 {
    let start = before.len().saturating_sub(256);
    let slice = &before[start..];
    let mut search_end = slice.len();
    while search_end >= 3 {
        let Some(rel) = slice[..search_end].windows(3).rposition(|w| w == b"obj") else {
            return 0;
        };
        if rel > 0 && is_ws(slice[rel - 1]) && is_boundary(slice, rel + 3) {
            let mut p = rel;
            while p > 0 && is_ws(slice[p - 1]) {
                p -= 1;
            }
            let gen_end = p;
            while p > 0 && slice[p - 1].is_ascii_digit() {
                p -= 1;
            }
            if p == gen_end {
                search_end = rel;
                continue;
            }
            while p > 0 && is_ws(slice[p - 1]) {
                p -= 1;
            }
            let num_end = p;
            while p > 0 && slice[p - 1].is_ascii_digit() {
                p -= 1;
            }
            if p == num_end {
                search_end = rel;
                continue;
            }
            if let Ok(s) = std::str::from_utf8(&slice[p..num_end]) {
                if let Ok(id) = s.parse::<u32>() {
                    return id;
                }
            }
            return 0;
        }
        search_end = rel;
    }
    0
}

fn parse_indirect_obj_ref(src: &[u8], cursor: &mut usize) -> Option<u32> {
    let mut p = *cursor;
    while p < src.len() && is_ws(src[p]) {
        p += 1;
    }
    if !src.get(p).is_some_and(u8::is_ascii_digit) {
        return None;
    }
    let mut obj_num = 0u64;
    while let Some(&b) = src.get(p) {
        if !b.is_ascii_digit() {
            break;
        }
        obj_num = obj_num.saturating_mul(10).saturating_add((b - b'0') as u64);
        if obj_num > 0xFFFF_FFFF {
            return None;
        }
        p += 1;
    }
    if obj_num == 0 {
        return None;
    }
    while p < src.len() && is_ws(src[p]) {
        p += 1;
    }
    if !src.get(p).is_some_and(u8::is_ascii_digit) {
        return None;
    }
    while src.get(p).is_some_and(u8::is_ascii_digit) {
        p += 1;
    }
    while p < src.len() && is_ws(src[p]) {
        p += 1;
    }
    if src.get(p).copied() != Some(b'R') || !is_boundary(src, p + 1) {
        return None;
    }
    *cursor = p + 1;
    Some(obj_num as u32)
}

fn parse_font_resource_dict(
    dict: &[u8],
    owner_obj: u32,
    owner_to_font: &mut HashMap<u32, HashMap<String, u32>>,
    fallback_font_map: &mut HashMap<String, u32>,
) {
    let mut k = 0usize;
    while k < dict.len() {
        if dict[k] == b'/' {
            k += 1;
            let ns = k;
            while k < dict.len() && !is_ws(dict[k]) && !is_delim(dict[k]) {
                k += 1;
            }
            if k > ns {
                let fname = String::from_utf8_lossy(&dict[ns..k]).into_owned();
                if let Some(fobj) = parse_indirect_obj_ref(dict, &mut k) {
                    if owner_obj > 0 {
                        owner_to_font.entry(owner_obj).or_default().insert(fname.clone(), fobj);
                    }
                    fallback_font_map.entry(fname).or_insert(fobj);
                }
            }
        } else {
            k += 1;
        }
    }
}

#[allow(clippy::too_many_arguments)]
fn harvest_links(
    src: &[u8],
    font_to_cmap: &mut HashMap<u32, u32>,
    owner_to_font: &mut HashMap<u32, HashMap<String, u32>>,
    stream_to_owner: &mut HashMap<u32, u32>,
    owner_to_indirect_font_dict: &mut HashMap<u32, u32>,
    fallback_font_map: &mut HashMap<String, u32>,
    is_cancelled: &mut dyn FnMut() -> bool,
) {
    let mut iter = 0usize;

    // 1. /ToUnicode M G R
    let mut pos = 0usize;
    while let Some(tu) = find_bytes(src, b"/ToUnicode", pos) {
        iter = iter.wrapping_add(1);
        if (iter & 0x3FF) == 0 && is_cancelled() {
            return;
        }
        if is_boundary(src, tu + 10) {
            let mut p = tu + 10;
            if let Some(target) = parse_indirect_obj_ref(src, &mut p) {
                let owner = parse_preceding_object_id(&src[..tu]);
                if owner > 0 {
                    font_to_cmap.insert(owner, target);
                }
            }
        }
        pos = tu + 10;
    }

    // 2. /Font << ... >> or /Font M 0 R
    pos = 0;
    while let Some(fp) = find_bytes(src, b"/Font", pos) {
        iter = iter.wrapping_add(1);
        if (iter & 0x3FF) == 0 && is_cancelled() {
            return;
        }
        if is_boundary(src, fp + 5) {
            let owner = parse_preceding_object_id(&src[..fp]);
            let mut p = fp + 5;
            while p < src.len() && is_ws(src[p]) {
                p += 1;
            }
            if src.get(p..p + 2) == Some(b"<<") {
                p += 2;
                if let Some(close) = find_bytes(src, b">>", p) {
                    if close - p < 8192 {
                        parse_font_resource_dict(&src[p..close], owner, owner_to_font, fallback_font_map);
                    }
                }
            } else if owner > 0 {
                if let Some(ind) = parse_indirect_obj_ref(src, &mut p) {
                    owner_to_indirect_font_dict.insert(owner, ind);
                }
            }
        }
        pos = fp + 5;
    }

    // 2b. Resolve standalone indirect font dicts
    if !owner_to_indirect_font_dict.is_empty() {
        let mut seen = HashSet::new();
        let targets: Vec<u32> = owner_to_indirect_font_dict.values().copied().collect();
        for font_dict_obj in targets {
            if is_cancelled() {
                return;
            }
            if !seen.insert(font_dict_obj) || owner_to_font.contains_key(&font_dict_obj) {
                continue;
            }
            let needle = format!("{font_dict_obj} 0 obj");
            let nb = needle.as_bytes();
            let mut from = 0usize;
            while let Some(op) = find_bytes(src, nb, from) {
                iter = iter.wrapping_add(1);
                if (iter & 0x3FF) == 0 && is_cancelled() {
                    return;
                }
                let left_ok = op == 0 || !src[op - 1].is_ascii_digit();
                if left_ok {
                    let after = op + nb.len();
                    let limit = find_bytes(src, b"endobj", after)
                        .unwrap_or(src.len())
                        .min(after.saturating_add(8192));
                    let slice = &src[after..limit];
                    if let Some(od) = find_bytes(slice, b"<<", 0) {
                        if let Some(cd) = find_bytes(slice, b">>", od + 2) {
                            parse_font_resource_dict(&slice[od + 2..cd], font_dict_obj, owner_to_font, fallback_font_map);
                        }
                    }
                    break;
                }
                from = op + nb.len();
            }
        }
    }

    // 3. Page /Contents -> enclosing Page / /Resources owner
    pos = 0;
    while let Some(cp) = find_bytes(src, b"/Contents", pos) {
        iter = iter.wrapping_add(1);
        if (iter & 0x3FF) == 0 && is_cancelled() {
            return;
        }
        if is_boundary(src, cp + 9) {
            let page_obj = parse_preceding_object_id(&src[..cp]);
            let lookback = cp.saturating_sub(4096);
            let before = &src[lookback..cp];
            let body_start = before
                .windows(3)
                .rposition(|w| w == b"obj")
                .map_or(lookback, |r| lookback + r + 3);
            let body_end = find_bytes(src, b"endobj", cp + 9)
                .unwrap_or(src.len())
                .min(cp.saturating_add(4096));
            let page_body = &src[body_start..body_end];

            let mut res_owner = page_obj;
            let mut r_from = 0usize;
            while let Some(rp) = find_bytes(page_body, b"/Resources", r_from) {
                if is_boundary(page_body, rp + 10) {
                    let mut p = rp + 10;
                    if let Some(ind_res) = parse_indirect_obj_ref(page_body, &mut p) {
                        res_owner = ind_res;
                    }
                    break;
                }
                r_from = rp + 10;
            }

            if res_owner > 0 {
                let mut p = cp + 9;
                while p < src.len() && is_ws(src[p]) {
                    p += 1;
                }
                if src.get(p).copied() == Some(b'[') {
                    p += 1;
                    let limit = find_bytes(src, b"]", p)
                        .unwrap_or(src.len())
                        .min(p.saturating_add(4096));
                    let arr = &src[p..limit];
                    let mut ap = 0usize;
                    while ap < arr.len() {
                        if let Some(s_obj) = parse_indirect_obj_ref(arr, &mut ap) {
                            stream_to_owner.insert(s_obj, res_owner);
                        } else {
                            ap += 1;
                        }
                    }
                } else if let Some(s_obj) = parse_indirect_obj_ref(src, &mut p) {
                    stream_to_owner.insert(s_obj, res_owner);
                }
            }
        }
        pos = cp + 9;
    }
}

fn read_literal_string(src: &[u8], pos: &mut usize) -> Vec<u8> {
    let mut out = Vec::new();
    *pos += 1; // skip '('
    let mut depth = 1i32;
    while *pos < src.len() && depth > 0 {
        let ch = src[*pos];
        *pos += 1;
        if ch == b'\\' {
            let Some(&esc) = src.get(*pos) else {
                break;
            };
            *pos += 1;
            match esc {
                b'n' => out.push(b'\n'),
                b'r' => out.push(b'\r'),
                b't' => out.push(b'\t'),
                b'b' => out.push(0x08),
                b'f' => out.push(0x0C),
                b'(' => out.push(b'('),
                b')' => out.push(b')'),
                b'\\' => out.push(b'\\'),
                b'\r' => {
                    if src.get(*pos).copied() == Some(b'\n') {
                        *pos += 1;
                    }
                }
                b'\n' => {}
                b'0'..=b'7' => {
                    let mut oct = (esc - b'0') as u32;
                    for _ in 0..2 {
                        if let Some(&d) = src.get(*pos) {
                            if (b'0'..=b'7').contains(&d) {
                                oct = oct * 8 + (d - b'0') as u32;
                                *pos += 1;
                            } else {
                                break;
                            }
                        }
                    }
                    out.push((oct & 0xFF) as u8);
                }
                other => out.push(other),
            }
        } else if ch == b'(' {
            depth += 1;
            out.push(b'(');
        } else if ch == b')' {
            depth -= 1;
            if depth > 0 {
                out.push(b')');
            }
        } else {
            out.push(ch);
        }
    }
    out
}

fn decode_fallback_string(bytes: &[u8], fallback_decode: &mut dyn FnMut(&[u8]) -> Option<String>) -> String {
    if bytes.is_empty() {
        return String::new();
    }
    if bytes.starts_with(&[0xFE, 0xFF]) {
        return decode_utf16be_pdf(bytes);
    }
    if let Ok(s) = std::str::from_utf8(bytes) {
        return s.to_string();
    }
    if let Some(s) = fallback_decode(bytes) {
        return s;
    }
    bytes
        .iter()
        .filter(|&&b| b >= 0x20 || b == b'\t' || b == b'\n')
        .map(|&b| b as char)
        .collect()
}

fn decode_pdf_string(
    raw: &[u8],
    is_hex: bool,
    active_cmap: Option<&PdfCMap>,
    fallback_cmap: &PdfCMap,
    fallback_decode: &mut dyn FnMut(&[u8]) -> Option<String>,
) -> String {
    if raw.is_empty() {
        return String::new();
    }
    if raw.starts_with(&[0xFE, 0xFF]) {
        return decode_utf16be_pdf(raw);
    }
    if let Some(cm) = active_cmap {
        if let Some(s) = cm.decode_bytes(raw) {
            if !s.is_empty() {
                return s;
            }
        }
    }
    if is_hex && !fallback_cmap.is_empty() {
        if let Some(s) = fallback_cmap.decode_bytes(raw) {
            if !s.is_empty() {
                return s;
            }
        }
    }
    if is_hex && raw.len() >= 2 && raw.len() % 2 == 0 {
        let looks_utf16be = raw.chunks_exact(2).any(|pair| {
            let u16v = u16::from_be_bytes([pair[0], pair[1]]);
            (0x4E00..=0x9FFF).contains(&u16v) || (pair[0] == 0x00 && pair[1] >= 0x20)
        });
        if looks_utf16be {
            return decode_utf16be_pdf(raw);
        }
    }
    decode_fallback_string(raw, fallback_decode)
}

fn skip_inline_image(content: &[u8], after_bi: usize) -> usize {
    let id_limit = content.len().min(after_bi.saturating_add(4096));
    let mut p = after_bi;
    let mut data_start = None;
    while p + 2 <= id_limit {
        let Some(cand) = find_bytes(&content[..id_limit], b"ID", p) else {
            break;
        };
        let left_ok = cand == 0 || is_ws(content[cand - 1]) || is_delim(content[cand - 1]);
        let right_ok = content.get(cand + 2).is_some_and(|&b| is_ws(b));
        if left_ok && right_ok {
            data_start = Some(cand + 3);
            break;
        }
        p = cand + 2;
    }
    let Some(mut q) = data_start else {
        return after_bi;
    };
    while let Some(ei) = find_bytes(content, b"EI", q) {
        let left_ws = ei > 0 && is_ws(content[ei - 1]);
        let right_ok = is_boundary(content, ei + 2);
        if left_ws && right_ok {
            return ei + 2;
        }
        q = ei + 2;
    }
    content.len()
}

fn parse_number_token(content: &[u8], pos: &mut usize) -> Option<f64> {
    let start = *pos;
    *pos += 1;
    while let Some(&b) = content.get(*pos) {
        if b.is_ascii_digit() || b == b'.' {
            *pos += 1;
        } else {
            break;
        }
    }
    let s = std::str::from_utf8(&content[start..*pos]).ok()?;
    match s.parse::<f64>() {
        Ok(v) if v.is_finite() => Some(v),
        _ => {
            *pos = start;
            None
        }
    }
}

enum ArrayElem {
    Num(f64),
    Text(String),
}

#[allow(clippy::too_many_arguments)]
fn parse_content_stream(
    content: &[u8],
    scoped_map: Option<&HashMap<String, u32>>,
    fallback_name_map: &HashMap<String, u32>,
    cmaps_by_obj: &HashMap<u32, PdfCMap>,
    fallback_cmap: &PdfCMap,
    out: &mut String,
    is_cancelled: &mut dyn FnMut() -> bool,
    fallback_decode: &mut dyn FnMut(&[u8]) -> Option<String>,
) {
    if find_bytes(content, b"Tj", 0).is_none()
        && find_bytes(content, b"TJ", 0).is_none()
        && find_bytes(content, b"BT", 0).is_none()
    {
        return;
    }

    let mut active_cmap: Option<&PdfCMap> = None;
    let mut pending_name = String::new();
    let mut num_stack: Vec<f64> = Vec::new();
    let mut last_str = String::new();
    let mut last_arr: Vec<ArrayElem> = Vec::new();
    let mut has_last_y = false;
    let mut last_y = 0.0f64;

    let emit_nl = |dst: &mut String| {
        if !dst.is_empty() && !dst.ends_with('\n') && dst.len() < MAX_PDF_EXTRACTED_CHARS {
            dst.push('\n');
        }
    };
    let append_safe = |dst: &mut String, txt: &str| {
        if dst.len() >= MAX_PDF_EXTRACTED_CHARS {
            return;
        }
        for ch in txt.chars() {
            if ch == '\0' {
                continue;
            }
            if dst.len() + ch.len_utf8() > MAX_PDF_EXTRACTED_CHARS {
                break;
            }
            dst.push(ch);
        }
    };

    let mut pos = 0usize;
    let mut iter = 0usize;
    while pos < content.len() && out.len() < MAX_PDF_EXTRACTED_CHARS {
        iter = iter.wrapping_add(1);
        if (iter & 0x3FF) == 0 && is_cancelled() {
            return;
        }
        let ch = content[pos];
        if is_ws(ch) {
            pos += 1;
            continue;
        }
        if ch == b'%' {
            while pos < content.len() && content[pos] != b'\n' && content[pos] != b'\r' {
                pos += 1;
            }
            continue;
        }
        if ch == b'/' {
            pos += 1;
            let ns = pos;
            while pos < content.len() && !is_ws(content[pos]) && !is_delim(content[pos]) {
                pos += 1;
            }
            pending_name = String::from_utf8_lossy(&content[ns..pos]).into_owned();
            continue;
        }
        if ch == b'(' {
            let raw = read_literal_string(content, &mut pos);
            last_str = decode_pdf_string(&raw, false, active_cmap, fallback_cmap, fallback_decode);
            continue;
        }
        if ch == b'<' {
            if content.get(pos + 1).copied() == Some(b'<') {
                pos += 2;
                let mut depth = 1i32;
                while pos + 1 < content.len() && depth > 0 {
                    if content[pos] == b'<' && content[pos + 1] == b'<' {
                        depth += 1;
                        pos += 2;
                    } else if content[pos] == b'>' && content[pos + 1] == b'>' {
                        depth -= 1;
                        pos += 2;
                    } else {
                        pos += 1;
                    }
                }
            } else if let Some(close) = find_bytes(content, b">", pos + 1) {
                let raw = decode_hex_bytes(&content[pos + 1..close]);
                pos = close + 1;
                last_str = decode_pdf_string(&raw, true, active_cmap, fallback_cmap, fallback_decode);
            } else {
                break;
            }
            continue;
        }
        if ch == b'[' {
            last_arr.clear();
            pos += 1;
            let mut depth = 1i32;
            while pos < content.len() && depth > 0 {
                iter = iter.wrapping_add(1);
                if (iter & 0x3FF) == 0 && is_cancelled() {
                    return;
                }
                let ac = content[pos];
                if is_ws(ac) {
                    pos += 1;
                    continue;
                }
                if ac == b'%' {
                    while pos < content.len() && content[pos] != b'\n' && content[pos] != b'\r' {
                        pos += 1;
                    }
                    continue;
                }
                if ac == b'[' {
                    depth += 1;
                    pos += 1;
                    continue;
                }
                if ac == b']' {
                    depth -= 1;
                    pos += 1;
                    continue;
                }
                if ac == b'(' {
                    let raw = read_literal_string(content, &mut pos);
                    if depth == 1 {
                        let txt = decode_pdf_string(&raw, false, active_cmap, fallback_cmap, fallback_decode);
                        last_arr.push(ArrayElem::Text(txt));
                    }
                    continue;
                }
                if ac == b'<' && content.get(pos + 1).copied() != Some(b'<') {
                    let Some(close) = find_bytes(content, b">", pos + 1) else {
                        pos = content.len();
                        break;
                    };
                    let raw = decode_hex_bytes(&content[pos + 1..close]);
                    pos = close + 1;
                    if depth == 1 {
                        let txt = decode_pdf_string(&raw, true, active_cmap, fallback_cmap, fallback_decode);
                        last_arr.push(ArrayElem::Text(txt));
                    }
                    continue;
                }
                if ac.is_ascii_digit() || matches!(ac, b'-' | b'+' | b'.') {
                    if let Some(val) = parse_number_token(content, &mut pos) {
                        if depth == 1 {
                            last_arr.push(ArrayElem::Num(val));
                        }
                        continue;
                    }
                }
                pos += 1;
            }
            continue;
        }
        if ch.is_ascii_digit() || matches!(ch, b'-' | b'+' | b'.') {
            if let Some(val) = parse_number_token(content, &mut pos) {
                if num_stack.len() >= 16 {
                    num_stack.remove(0);
                }
                num_stack.push(val);
                continue;
            }
        }

        let op_start = pos;
        if ch == b'\'' || ch == b'"' {
            pos += 1;
        } else {
            while pos < content.len() && !is_ws(content[pos]) && !is_delim(content[pos]) {
                pos += 1;
            }
        }
        if pos == op_start {
            pos += 1;
            continue;
        }
        let op = &content[op_start..pos];
        match op {
            b"BI" => {
                num_stack.clear();
                pos = skip_inline_image(content, pos);
            }
            b"Tf" => {
                if !pending_name.is_empty() {
                    let cmap_obj = scoped_map
                        .and_then(|m| m.get(&pending_name).copied())
                        .or_else(|| fallback_name_map.get(&pending_name).copied())
                        .unwrap_or(0);
                    active_cmap = if cmap_obj > 0 { cmaps_by_obj.get(&cmap_obj) } else { None };
                }
                num_stack.clear();
            }
            b"BT" | b"ET" => num_stack.clear(),
            b"T*" => {
                emit_nl(out);
                num_stack.clear();
            }
            b"Td" | b"TD" => {
                if num_stack.len() >= 2 {
                    let tx = num_stack[num_stack.len() - 2];
                    let ty = num_stack[num_stack.len() - 1];
                    if ty.abs() > 0.25 {
                        emit_nl(out);
                        if has_last_y {
                            last_y += ty;
                        }
                    } else if tx > 8.0 && !out.is_empty() && !out.ends_with('\n') && !out.ends_with(' ') {
                        out.push(' ');
                    }
                }
                num_stack.clear();
            }
            b"Tm" => {
                if num_stack.len() >= 6 {
                    let new_y = *num_stack.last().unwrap_or(&0.0);
                    if has_last_y && (new_y - last_y).abs() > 1.5 {
                        emit_nl(out);
                    }
                    last_y = new_y;
                    has_last_y = true;
                }
                num_stack.clear();
            }
            b"Tj" => {
                append_safe(out, &last_str);
                last_str.clear();
                num_stack.clear();
            }
            b"'" | b"\"" => {
                emit_nl(out);
                append_safe(out, &last_str);
                last_str.clear();
                num_stack.clear();
            }
            b"TJ" => {
                for elem in last_arr.drain(..) {
                    match elem {
                        ArrayElem::Num(n) => {
                            if n < -180.0 && !out.is_empty() && !out.ends_with(' ') && !out.ends_with('\n') {
                                let prev = out.chars().last().unwrap_or(' ');
                                if (prev as u32) < 0x3000 || n < -600.0 {
                                    out.push(' ');
                                }
                            }
                        }
                        ArrayElem::Text(t) => {
                            if !t.is_empty() {
                                append_safe(out, &t);
                            }
                        }
                    }
                }
                num_stack.clear();
            }
            _ => num_stack.clear(),
        }
    }
    if !out.is_empty() && !out.ends_with('\n') && out.len() < MAX_PDF_EXTRACTED_CHARS {
        out.push('\n');
    }
}

fn has_readable_pdf_text(s: &str) -> bool {
    s.chars().any(|c| (c as u32) > 0x20 && c != '\u{FFFD}')
}

/// Extract searchable UTF-8 text from an in-memory PDF/AI byte slice.
pub fn extract_pdf_text(
    data: &[u8],
    mut is_cancelled: impl FnMut() -> bool,
    mut fallback_decode: impl FnMut(&[u8]) -> Option<String>,
) -> Option<String> {
    if data.len() < 16 {
        return None;
    }
    let head = &data[..data.len().min(1024)];
    find_bytes(head, b"%PDF-", 0)?;

    let mut font_to_cmap: HashMap<u32, u32> = HashMap::new();
    let mut owner_to_font: HashMap<u32, HashMap<String, u32>> = HashMap::new();
    let mut stream_to_owner: HashMap<u32, u32> = HashMap::new();
    let mut owner_to_ind_font: HashMap<u32, u32> = HashMap::new();
    let mut fallback_font_map: HashMap<String, u32> = HashMap::new();

    harvest_links(
        data,
        &mut font_to_cmap,
        &mut owner_to_font,
        &mut stream_to_owner,
        &mut owner_to_ind_font,
        &mut fallback_font_map,
        &mut is_cancelled,
    );
    let mut known_to_unicode: HashSet<u32> = font_to_cmap.values().copied().filter(|&id| id > 0).collect();

    struct DecodedStream {
        obj_id: u32,
        is_cmap: bool,
        is_obj_stm: bool,
        payload: Vec<u8>,
    }
    let mut streams: Vec<DecodedStream> = Vec::new();
    let mut total_decomp = 0usize;
    let mut search = 0usize;

    while search < data.len() && total_decomp < MAX_TOTAL_PDF_DECOMPRESSED_BYTES {
        if is_cancelled() {
            return None;
        }
        let Some(sk) = find_bytes(data, b"stream", search) else {
            break;
        };
        if sk > 0 && (data[sk - 1].is_ascii_alphabetic() || data[sk - 1] == b'/') {
            search = sk + 6;
            continue;
        }
        let mut data_start = sk + 6;
        while data_start < data.len() && matches!(data[data_start], b' ' | b'\t') {
            data_start += 1;
        }
        if data.get(data_start).copied() == Some(b'\r') {
            data_start += 1;
            if data.get(data_start).copied() == Some(b'\n') {
                data_start += 1;
            }
        } else if data.get(data_start).copied() == Some(b'\n') {
            data_start += 1;
        } else {
            search = sk + 6;
            continue;
        }

        let lookback = sk.saturating_sub(4096);
        let hdr_slice = &data[lookback..sk];
        let Some(dict_close) = hdr_slice.windows(2).rposition(|w| w == b">>") else {
            search = data_start;
            continue;
        };
        let mut depth = 0i32;
        let mut dict_open = None;
        let mut k = dict_close + 2;
        while k >= 2 {
            if hdr_slice[k - 1] == b'>' && hdr_slice[k - 2] == b'>' {
                depth += 1;
                k -= 2;
            } else if hdr_slice[k - 1] == b'<' && hdr_slice[k - 2] == b'<' {
                depth -= 1;
                if depth == 0 {
                    dict_open = Some(k - 2);
                    break;
                }
                k -= 2;
            } else {
                k -= 1;
            }
        }
        let Some(dopen) = dict_open else {
            search = data_start;
            continue;
        };
        let dict = &hdr_slice[dopen..dict_close + 2];
        let obj_id = parse_preceding_object_id(&data[..lookback + dopen]);

        let mut stream_len = 0usize;
        let mut after_end = None;
        let explicit_len = parse_dict_int_value(dict, b"/Length", -1);
        if explicit_len >= 0 {
            if let Some(cand_end) = data_start.checked_add(explicit_len as usize) {
                if cand_end <= data.len() {
                    let tail = &data[cand_end..cand_end.saturating_add(32).min(data.len())];
                    if let Some(es_rel) = find_bytes(tail, b"endstream", 0) {
                        stream_len = explicit_len as usize;
                        after_end = Some(cand_end + es_rel + 9);
                    }
                }
            }
        }
        if after_end.is_none() {
            let Some(es_abs) = find_bytes(data, b"endstream", data_start) else {
                break;
            };
            let mut trim = es_abs;
            if trim > data_start && data[trim - 1] == b'\n' {
                trim -= 1;
            }
            if trim > data_start && data[trim - 1] == b'\r' {
                trim -= 1;
            }
            stream_len = trim - data_start;
            after_end = Some(es_abs + 9);
        }
        search = after_end.unwrap_or(data.len());
        if stream_len == 0 {
            continue;
        }

        let is_explicit = obj_id > 0 && (stream_to_owner.contains_key(&obj_id) || known_to_unicode.contains(&obj_id));
        let is_binary_non_text = !is_explicit
            && (find_bytes(dict, b"/Subtype /Image", 0).is_some()
                || find_bytes(dict, b"/Subtype/Image", 0).is_some()
                || has_name_token(dict, b"/Length1")
                || has_name_token(dict, b"/Length2")
                || has_name_token(dict, b"/Length3")
                || has_name_token(dict, b"/FontFile")
                || has_name_token(dict, b"/FontFile2")
                || has_name_token(dict, b"/FontFile3")
                || find_bytes(dict, b"/CIDFontType0C", 0).is_some()
                || find_bytes(dict, b"/Type1C", 0).is_some()
                || find_bytes(dict, b"/OpenType", 0).is_some()
                || find_bytes(dict, b"/Type /XRef", 0).is_some()
                || find_bytes(dict, b"/Type/XRef", 0).is_some()
                || find_bytes(dict, b"/Type /Metadata", 0).is_some()
                || find_bytes(dict, b"/Type/Metadata", 0).is_some()
                || find_bytes(dict, b"/Subtype /XML", 0).is_some()
                || find_bytes(dict, b"/Subtype/XML", 0).is_some()
                || (has_name_token(dict, b"/Alternate") && has_name_token(dict, b"/N")));
        if is_binary_non_text {
            continue;
        }

        let has_flate = has_name_token(dict, b"/FlateDecode") || has_name_token(dict, b"/Fl");
        if !has_flate && has_name_token(dict, b"/Filter") {
            continue;
        }

        let max_allowed = MAX_SINGLE_STREAM_DECOMPRESSED_BYTES.min(MAX_TOTAL_PDF_DECOMPRESSED_BYTES - total_decomp);
        let raw_slice = &data[data_start..data_start + stream_len];
        let mut payload = if has_flate {
            let inf = inflate_zlib_bounded(raw_slice, max_allowed)
                .or_else(|| inflate_raw_bounded(raw_slice, max_allowed))
                .or_else(|| {
                    let trimmed = raw_slice
                        .iter()
                        .position(|&b| !is_ws(b))
                        .map_or(&[][..], |idx| &raw_slice[idx..]);
                    if trimmed.is_empty() || trimmed.len() == raw_slice.len() {
                        None
                    } else {
                        inflate_zlib_bounded(trimmed, max_allowed)
                            .or_else(|| inflate_raw_bounded(trimmed, max_allowed))
                    }
                });
            let Some(res) = inf else {
                continue;
            };
            let mut buf = res.data;
            if !buf.is_empty() {
                let predictor = parse_dict_int_value(dict, b"/Predictor", 1);
                if predictor >= 10 {
                    let cols = parse_dict_int_value(dict, b"/Columns", 1);
                    let clrs = parse_dict_int_value(dict, b"/Colors", 1);
                    let bpc = parse_dict_int_value(dict, b"/BitsPerComponent", 8);
                    buf = undo_png_predictor(buf, cols, clrs, bpc);
                }
            }
            buf
        } else {
            raw_slice[..raw_slice.len().min(max_allowed)].to_vec()
        };

        if payload.is_empty() {
            continue;
        }
        total_decomp = total_decomp.saturating_add(payload.len());

        let is_obj_stm = has_name_token(dict, b"/ObjStm");
        let is_cmap = find_bytes(&payload, b"begincmap", 0).is_some()
            || find_bytes(&payload, b"beginbfchar", 0).is_some()
            || find_bytes(&payload, b"beginbfrange", 0).is_some();

        if is_obj_stm {
            harvest_links(
                &payload,
                &mut font_to_cmap,
                &mut owner_to_font,
                &mut stream_to_owner,
                &mut owner_to_ind_font,
                &mut fallback_font_map,
                &mut is_cancelled,
            );
            for &cmap_obj in font_to_cmap.values() {
                if cmap_obj > 0 {
                    known_to_unicode.insert(cmap_obj);
                }
            }
        }
        payload.shrink_to_fit();
        streams.push(DecodedStream {
            obj_id,
            is_cmap,
            is_obj_stm,
            payload,
        });
    }

    // Pass 1: Build per-object CMaps and merged fallback CMap
    let mut cmaps_by_obj: HashMap<u32, PdfCMap> = HashMap::new();
    let mut merged_fallback = PdfCMap::default();
    for entry in &streams {
        if !entry.is_cmap {
            continue;
        }
        if is_cancelled() {
            return None;
        }
        let cm = parse_to_unicode_cmap(&entry.payload, &mut is_cancelled);
        if !cm.is_empty() {
            merged_fallback.merge_from(&cm);
            if entry.obj_id > 0 {
                cmaps_by_obj.insert(entry.obj_id, cm);
            }
        }
    }

    let mut owner_to_font_cmap: HashMap<u32, HashMap<String, u32>> = HashMap::new();
    for (owner, fmap) in &owner_to_font {
        let mut resolved = HashMap::new();
        for (fname, fobj) in fmap {
            if let Some(&cm) = font_to_cmap.get(fobj) {
                resolved.insert(fname.clone(), cm);
            }
        }
        owner_to_font_cmap.insert(*owner, resolved);
    }

    let mut fallback_name_to_cmap: HashMap<String, u32> = HashMap::new();
    for (fname, fobj) in &fallback_font_map {
        if let Some(&cm) = font_to_cmap.get(fobj) {
            fallback_name_to_cmap.insert(fname.clone(), cm);
        }
    }

    // Pass 2: Extract text from content streams
    let mut out = String::new();
    for entry in &streams {
        if entry.is_cmap || entry.is_obj_stm {
            continue;
        }
        if is_cancelled() {
            return None;
        }
        let scoped = if entry.obj_id > 0 {
            let mut owner = stream_to_owner.get(&entry.obj_id).copied().unwrap_or(entry.obj_id);
            if let Some(&ind) = owner_to_ind_font.get(&owner) {
                owner = ind;
            }
            owner_to_font_cmap.get(&owner).filter(|m| !m.is_empty())
        } else {
            None
        };
        parse_content_stream(
            &entry.payload,
            scoped,
            &fallback_name_to_cmap,
            &cmaps_by_obj,
            &merged_fallback,
            &mut out,
            &mut is_cancelled,
            &mut fallback_decode,
        );
        if out.len() >= MAX_PDF_EXTRACTED_CHARS {
            break;
        }
    }

    has_readable_pdf_text(&out).then_some(out)
}
