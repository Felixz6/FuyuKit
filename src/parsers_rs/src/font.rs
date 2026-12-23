#![forbid(unsafe_code)]

//! Safe SFNT / TTF / OTF / TTC / WOFF1 metadata parser and standalone TTC face extractor.
//! Uses pure-Rust `miniz_oxide` for WOFF1 table decompression.

use std::borrow::Cow;
use std::collections::HashMap;

use crate::inflate::inflate_zlib_bounded;
use crate::json::JsonBuf;
use crate::reader::{decode_utf16be_to_string, read_be_i32, read_be_u16, read_be_u32};

const MAX_WOFF_TABLE_BYTES: usize = 8 * 1024 * 1024;

#[derive(Default)]
struct FontAxis {
    tag: String,
    min_value: f32,
    default_value: f32,
    max_value: f32,
}

#[derive(Default)]
struct FontMeta {
    ok: bool,
    format: String,
    family_name: String,
    subfamily_name: String,
    full_name: String,
    version: String,
    copyright: String,
    designer: String,
    glyph_count: u32,
    weight_class: u32,
    is_italic: bool,
    is_variable: bool,
    has_cjk_support: bool,
    face_count: u32,
    face_names: Vec<String>,
    axes: Vec<FontAxis>,
}

fn name_priority(platform_id: u16, lang_id: u16) -> i32 {
    if platform_id == 3 && lang_id == 0x0804 {
        100
    } else if platform_id == 3 && lang_id == 0x0409 {
        90
    } else if platform_id == 3 {
        70
    } else if platform_id == 0 {
        60
    } else if platform_id == 1 && lang_id == 0 {
        40
    } else {
        10
    }
}

fn parse_name_table(tbl: &[u8], out: &mut FontMeta) {
    let Some(count) = read_be_u16(tbl, 2) else {
        return;
    };
    let Some(string_offset) = read_be_u16(tbl, 4) else {
        return;
    };
    let string_offset = string_offset as usize;
    if string_offset >= tbl.len() {
        return;
    }

    let mut best: HashMap<u16, (i32, String)> = HashMap::new();
    for i in 0..count as usize {
        let Some(rec_off) = 6usize.checked_add(i.saturating_mul(12)) else {
            break;
        };
        if rec_off.saturating_add(12) > tbl.len() {
            break;
        }
        let platform_id = read_be_u16(tbl, rec_off).unwrap_or(0);
        let encoding_id = read_be_u16(tbl, rec_off + 2).unwrap_or(0);
        let lang_id = read_be_u16(tbl, rec_off + 4).unwrap_or(0);
        let name_id = read_be_u16(tbl, rec_off + 6).unwrap_or(0);
        let str_len = read_be_u16(tbl, rec_off + 8).unwrap_or(0) as usize;
        let str_off = read_be_u16(tbl, rec_off + 10).unwrap_or(0) as usize;

        if !matches!(name_id, 0 | 1 | 2 | 4 | 5 | 9 | 16 | 17) || str_len == 0 {
            continue;
        }
        let Some(abs_off) = string_offset.checked_add(str_off) else {
            continue;
        };
        let Some(abs_end) = abs_off.checked_add(str_len) else {
            continue;
        };
        let Some(raw) = tbl.get(abs_off..abs_end) else {
            continue;
        };

        let decoded = if platform_id == 3 || platform_id == 0 {
            decode_utf16be_to_string(raw)
        } else if platform_id == 1 && encoding_id == 0 {
            String::from_utf8_lossy(raw).into_owned()
        } else {
            String::new()
        };
        if decoded.is_empty() {
            continue;
        }

        let prio = name_priority(platform_id, lang_id);
        match best.get(&name_id) {
            Some((old_prio, _)) if *old_prio >= prio => {}
            _ => {
                best.insert(name_id, (prio, decoded));
            }
        }
    }

    let pick = |primary: u16, fallback: Option<u16>| -> String {
        if let Some((_, v)) = best.get(&primary) {
            return v.clone();
        }
        if let Some(fb) = fallback {
            if let Some((_, v)) = best.get(&fb) {
                return v.clone();
            }
        }
        String::new()
    };

    if out.family_name.is_empty() {
        out.family_name = pick(16, Some(1));
    }
    if out.subfamily_name.is_empty() {
        out.subfamily_name = pick(17, Some(2));
    }
    if out.full_name.is_empty() {
        out.full_name = pick(4, Some(1));
    }
    if out.version.is_empty() {
        out.version = pick(5, None);
    }
    if out.copyright.is_empty() {
        out.copyright = pick(0, None);
    }
    if out.designer.is_empty() {
        out.designer = pick(9, None);
    }
}

fn parse_sfnt_tables(tables: &HashMap<u32, Cow<'_, [u8]>>, out: &mut FontMeta) {
    if let Some(name_tbl) = tables.get(&0x6E61_6D65) {
        parse_name_table(name_tbl, out);
    }
    if let Some(maxp) = tables.get(&0x6D61_7870) {
        if let Some(glyphs) = read_be_u16(maxp, 4) {
            out.glyph_count = glyphs as u32;
        }
    }
    if let Some(os2) = tables.get(&0x4F53_2F32) {
        if os2.len() >= 64 {
            out.weight_class = read_be_u16(os2, 4).unwrap_or(400) as u32;
            let fs_sel = read_be_u16(os2, 62).unwrap_or(0);
            out.is_italic = (fs_sel & 0x0001) != 0;
            let range2 = read_be_u32(os2, 46).unwrap_or(0);
            if (range2 & (1 << 27)) != 0 || (range2 & (1 << 17)) != 0 || (range2 & (1 << 24)) != 0 {
                out.has_cjk_support = true;
            }
        }
    }
    if let Some(fvar) = tables.get(&0x6676_6172) {
        if fvar.len() >= 16 {
            let axis_off = read_be_u16(fvar, 4).unwrap_or(0) as usize;
            let axis_count = read_be_u16(fvar, 8).unwrap_or(0) as usize;
            let axis_size = read_be_u16(fvar, 10).unwrap_or(0) as usize;
            if axis_count > 0 && axis_size >= 20 {
                out.is_variable = true;
                for i in 0..axis_count.min(16) {
                    let Some(off) = axis_off.checked_add(i.saturating_mul(axis_size)) else {
                        break;
                    };
                    if off.saturating_add(20) > fvar.len() {
                        break;
                    }
                    let tag = String::from_utf8_lossy(&fvar[off..off + 4]).into_owned();
                    let min_value = read_be_i32(fvar, off + 4).unwrap_or(0) as f32 / 65536.0;
                    let default_value = read_be_i32(fvar, off + 8).unwrap_or(0) as f32 / 65536.0;
                    let max_value = read_be_i32(fvar, off + 12).unwrap_or(0) as f32 / 65536.0;
                    out.axes.push(FontAxis {
                        tag,
                        min_value,
                        default_value,
                        max_value,
                    });
                }
            }
        }
    }
}

fn parse_sfnt_at_offset(bytes: &[u8], offset: usize, out: &mut FontMeta) -> bool {
    let Some(sfnt_ver) = read_be_u32(bytes, offset) else {
        return false;
    };
    if !matches!(sfnt_ver, 0x0001_0000 | 0x4F54_544F | 0x7472_7565) {
        return false;
    }
    let Some(num_tables) = read_be_u16(bytes, offset + 4) else {
        return false;
    };
    let table_dir_end = match offset
        .checked_add(12)
        .and_then(|v| v.checked_add((num_tables as usize).saturating_mul(16)))
    {
        Some(v) if v <= bytes.len() => v,
        _ => return false,
    };
    let _ = table_dir_end;

    let mut tables: HashMap<u32, Cow<'_, [u8]>> = HashMap::new();
    for i in 0..num_tables as usize {
        let rec = offset + 12 + i * 16;
        let tag = read_be_u32(bytes, rec).unwrap_or(0);
        let tbl_off = read_be_u32(bytes, rec + 8).unwrap_or(0) as usize;
        let tbl_len = read_be_u32(bytes, rec + 12).unwrap_or(0) as usize;
        if let Some(end) = tbl_off.checked_add(tbl_len) {
            if let Some(slice) = bytes.get(tbl_off..end) {
                tables.insert(tag, Cow::Borrowed(slice));
            }
        }
    }
    parse_sfnt_tables(&tables, out);
    true
}

fn parse_woff1(bytes: &[u8], out: &mut FontMeta) -> bool {
    if bytes.len() < 44 || read_be_u32(bytes, 0) != Some(0x774F_4646) {
        return false;
    }
    let num_tables = read_be_u16(bytes, 12).unwrap_or(0) as usize;
    let Some(dir_end) = 44usize.checked_add(num_tables.saturating_mul(20)) else {
        return false;
    };
    if dir_end > bytes.len() {
        return false;
    }

    let mut tables: HashMap<u32, Cow<'_, [u8]>> = HashMap::new();
    for i in 0..num_tables {
        let rec = 44 + i * 20;
        let tag = read_be_u32(bytes, rec).unwrap_or(0);
        if !matches!(tag, 0x6E61_6D65 | 0x6D61_7870 | 0x4F53_2F32 | 0x6676_6172) {
            continue;
        }
        let off = read_be_u32(bytes, rec + 4).unwrap_or(0) as usize;
        let comp_len = read_be_u32(bytes, rec + 8).unwrap_or(0) as usize;
        let orig_len = read_be_u32(bytes, rec + 12).unwrap_or(0) as usize;
        if orig_len > MAX_WOFF_TABLE_BYTES {
            continue;
        }
        let Some(end) = off.checked_add(comp_len) else {
            continue;
        };
        let Some(slice) = bytes.get(off..end) else {
            continue;
        };
        if comp_len == orig_len {
            tables.insert(tag, Cow::Borrowed(slice));
        } else if let Some(inf) = inflate_zlib_bounded(slice, orig_len.max(1)) {
            tables.insert(tag, Cow::Owned(inf.data));
        }
    }
    parse_sfnt_tables(&tables, out);
    true
}

/// Inspect font bytes (TTF / OTF / TTC / WOFF1 / WOFF2 header) and return a JSON metadata string.
pub fn inspect_font_to_json(bytes: &[u8]) -> String {
    let mut info = FontMeta {
        weight_class: 400,
        face_count: 1,
        ..Default::default()
    };

    if bytes.len() >= 12 {
        match read_be_u32(bytes, 0).unwrap_or(0) {
            0x774F_4646 => {
                info.format = "WOFF".to_string();
                info.ok = parse_woff1(bytes, &mut info);
            }
            0x774F_4632 => {
                info.format = "WOFF2".to_string();
                info.ok = true;
            }
            0x7474_6366 => {
                info.format = "TTC".to_string();
                if bytes.len() >= 16 {
                    let num_faces = read_be_u32(bytes, 8).unwrap_or(0);
                    info.face_count = num_faces;
                    let header_end = 12usize.checked_add((num_faces as usize).saturating_mul(4));
                    if num_faces > 0 && header_end.is_some_and(|e| e <= bytes.len()) {
                        for i in 0..num_faces.min(32) {
                            let face_off = read_be_u32(bytes, 12 + (i as usize) * 4).unwrap_or(0) as usize;
                            let mut sub = FontMeta {
                                weight_class: 400,
                                face_count: 1,
                                ..Default::default()
                            };
                            if parse_sfnt_at_offset(bytes, face_off, &mut sub) {
                                let label = if !sub.full_name.is_empty() {
                                    sub.full_name.clone()
                                } else if !sub.family_name.is_empty() {
                                    sub.family_name.clone()
                                } else {
                                    format!("Face #{}", i + 1)
                                };
                                if i == 0 {
                                    info.family_name = sub.family_name;
                                    info.subfamily_name = sub.subfamily_name;
                                    info.full_name = sub.full_name;
                                    info.version = sub.version;
                                    info.copyright = sub.copyright;
                                    info.designer = sub.designer;
                                    info.glyph_count = sub.glyph_count;
                                    info.weight_class = sub.weight_class;
                                    info.is_italic = sub.is_italic;
                                    info.is_variable = sub.is_variable;
                                    info.has_cjk_support = sub.has_cjk_support;
                                    info.axes = sub.axes;
                                    info.ok = true;
                                }
                                info.face_names.push(label);
                            }
                        }
                    }
                }
            }
            0x4F54_544F => {
                info.format = "OTF".to_string();
                info.ok = parse_sfnt_at_offset(bytes, 0, &mut info);
            }
            0x0001_0000 | 0x7472_7565 => {
                info.format = "TTF".to_string();
                info.ok = parse_sfnt_at_offset(bytes, 0, &mut info);
            }
            _ => {}
        }
    }

    let mut j = JsonBuf::with_capacity(512);
    j.raw("{\"ok\":");
    j.push_bool(info.ok);
    j.raw(",\"format\":");
    j.push_str_escaped(&info.format);
    j.raw(",\"familyName\":");
    j.push_str_escaped(&info.family_name);
    j.raw(",\"subfamilyName\":");
    j.push_str_escaped(&info.subfamily_name);
    j.raw(",\"fullName\":");
    j.push_str_escaped(&info.full_name);
    j.raw(",\"version\":");
    j.push_str_escaped(&info.version);
    j.raw(",\"copyright\":");
    j.push_str_escaped(&info.copyright);
    j.raw(",\"designer\":");
    j.push_str_escaped(&info.designer);
    j.raw(",\"glyphCount\":");
    j.push_u32(info.glyph_count);
    j.raw(",\"weightClass\":");
    j.push_u32(info.weight_class);
    j.raw(",\"isItalic\":");
    j.push_bool(info.is_italic);
    j.raw(",\"isVariable\":");
    j.push_bool(info.is_variable);
    j.raw(",\"hasCjkSupport\":");
    j.push_bool(info.has_cjk_support);
    j.raw(",\"faceCount\":");
    j.push_u32(info.face_count);
    j.raw(",\"faceNames\":[");
    for (idx, n) in info.face_names.iter().enumerate() {
        if idx > 0 {
            j.raw(",");
        }
        j.push_str_escaped(n);
    }
    j.raw("],\"axes\":[");
    for (idx, a) in info.axes.iter().enumerate() {
        if idx > 0 {
            j.raw(",");
        }
        j.raw("{\"tag\":");
        j.push_str_escaped(&a.tag);
        j.raw(",\"minValue\":");
        j.push_f32(a.min_value);
        j.raw(",\"defaultValue\":");
        j.push_f32(a.default_value);
        j.raw(",\"maxValue\":");
        j.push_f32(a.max_value);
        j.raw("}");
    }
    j.raw("]}");
    j.into_string()
}

/// Extract a standalone TTF/OTF byte stream from a TrueType Collection (`.ttc`).
pub fn extract_standalone_ttf_from_ttc(bytes: &[u8], face_index: u32) -> Option<Vec<u8>> {
    if bytes.len() < 16 || read_be_u32(bytes, 0) != Some(0x7474_6366) {
        return None;
    }
    let num_faces = read_be_u32(bytes, 8)?;
    if face_index >= num_faces {
        return None;
    }
    let dir_end = 12usize.checked_add((num_faces as usize).checked_mul(4)?)?;
    if dir_end > bytes.len() {
        return None;
    }
    let face_off = read_be_u32(bytes, 12 + (face_index as usize) * 4)? as usize;
    if face_off.checked_add(12)? > bytes.len() {
        return None;
    }
    let num_tables = read_be_u16(bytes, face_off + 4)? as usize;
    if num_tables == 0 {
        return None;
    }
    let table_dir_end = face_off.checked_add(12)?.checked_add(num_tables.checked_mul(16)?)?;
    if table_dir_end > bytes.len() {
        return None;
    }

    struct RawTbl {
        tag: u32,
        checksum: u32,
        src_off: usize,
        len: usize,
    }
    let mut tables = Vec::with_capacity(num_tables);
    let mut total_data_bytes = 0usize;
    for i in 0..num_tables {
        let rec = face_off + 12 + i * 16;
        let tag = read_be_u32(bytes, rec)?;
        let checksum = read_be_u32(bytes, rec + 4)?;
        let src_off = read_be_u32(bytes, rec + 8)? as usize;
        let len = read_be_u32(bytes, rec + 12)? as usize;
        let end = src_off.checked_add(len)?;
        if end > bytes.len() {
            return None;
        }
        let padded = len.checked_add(3)? & !3;
        total_data_bytes = total_data_bytes.checked_add(padded)?;
        tables.push(RawTbl {
            tag,
            checksum,
            src_off,
            len,
        });
    }

    let header_size = 12usize.checked_add(num_tables.checked_mul(16)?)?;
    let total_size = header_size.checked_add(total_data_bytes)?;
    // Guard against absurdly huge synthesized allocations.
    if total_size > 128 * 1024 * 1024 {
        return None;
    }

    let mut out = vec![0u8; total_size];
    out[0..12].copy_from_slice(&bytes[face_off..face_off + 12]);

    let mut cursor = header_size;
    for (i, t) in tables.iter().enumerate() {
        let rec_out = 12 + i * 16;
        out[rec_out..rec_out + 4].copy_from_slice(&t.tag.to_be_bytes());
        out[rec_out + 4..rec_out + 8].copy_from_slice(&t.checksum.to_be_bytes());
        out[rec_out + 8..rec_out + 12].copy_from_slice(&(cursor as u32).to_be_bytes());
        out[rec_out + 12..rec_out + 16].copy_from_slice(&(t.len as u32).to_be_bytes());
        if t.len > 0 {
            out[cursor..cursor + t.len].copy_from_slice(&bytes[t.src_off..t.src_off + t.len]);
        }
        cursor += (t.len + 3) & !3;
    }
    Some(out)
}
