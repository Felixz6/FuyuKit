#![forbid(unsafe_code)]

//! Memory-safe Rust binary parsers for `DesignAndCadPreview.cpp`:
//! - PSD / PSB composite & PackBits decoder + `0x040C`/`0x0409` thumbnail extraction -> PNG bytes
//! - CDR ZIP page picker (via shared `zip::MemoryZip`) & RIFF `DISP` DIB locator
//! - DWG header/sentinel directory parser & embedded PNG span validator
//! - Binary / ASCII STL & Wavefront OBJ 3D mesh parser, normalization & uniform sampling
//! - DXF MTEXT cleaner & AutoCAD ACI color conversion

use std::collections::BTreeMap;

use crate::json::JsonBuf;
use crate::reader::{
    encode_base64_with_prefix, encode_rgba_to_png_bytes, find_bytes, read_be_i16, read_be_u16,
    read_be_u32, read_be_u64, read_le_f32, read_le_u32,
};
use crate::zip::MemoryZip;

const PNG_SIG: [u8; 8] = [0x89, b'P', b'N', b'G', 0x0D, 0x0A, 0x1A, 0x0A];
const DWG_SENTINEL: [u8; 16] = [
    0x1F, 0x25, 0x6D, 0x07, 0xD4, 0x36, 0x28, 0x28, 0x9D, 0x57, 0xCA, 0x3F, 0x9D, 0x44, 0x10, 0x2B,
];

fn psd_color_mode_label(mode: u16) -> &'static str {
    match mode {
        0 => "Bitmap",
        1 => "Grayscale",
        2 => "Indexed",
        3 => "RGB",
        4 => "CMYK",
        7 => "Multichannel",
        8 => "Duotone",
        9 => "Lab",
        _ => "Unknown",
    }
}

pub fn decode_packbits_row(src: &[u8], dst: &mut [u8]) {
    let mut in_pos = 0usize;
    let mut out_pos = 0usize;
    while in_pos < src.len() && out_pos < dst.len() {
        let hdr = src[in_pos] as i8;
        in_pos += 1;
        if hdr >= 0 {
            let count = (hdr as usize) + 1;
            let safe_in = count.min(src.len() - in_pos);
            let to_copy = safe_in.min(dst.len() - out_pos);
            dst[out_pos..out_pos + to_copy].copy_from_slice(&src[in_pos..in_pos + to_copy]);
            in_pos += safe_in;
            out_pos += to_copy;
        } else if hdr != -128 {
            let Some(&val) = src.get(in_pos) else {
                break;
            };
            in_pos += 1;
            let count = (1 - (hdr as i32)) as usize;
            let to_fill = count.min(dst.len() - out_pos);
            dst[out_pos..out_pos + to_fill].fill(val);
            out_pos += to_fill;
        }
    }
    if out_pos < dst.len() {
        dst[out_pos..].fill(0);
    }
}

fn extract_psd_thumbnail_resource(res_data: &[u8]) -> Option<(String, u32, u32)> {
    let mut pos = 0usize;
    while pos.saturating_add(12) <= res_data.len() {
        if &res_data[pos..pos + 4] != b"8BIM" {
            break;
        }
        let res_id = read_be_u16(res_data, pos + 4)?;
        let name_len = *res_data.get(pos + 6)? as usize;
        let padded_name = (name_len.saturating_add(2)) & !1;
        let len_off = pos.checked_add(6)?.checked_add(padded_name)?;
        let block_len = read_be_u32(res_data, len_off)? as usize;
        let data_off = len_off.checked_add(4)?;
        let data_end = data_off.checked_add(block_len)?;
        let blk = res_data.get(data_off..data_end)?;

        if (res_id == 1036 || res_id == 1033) && blk.len() > 28 {
            let fmt = read_be_u32(blk, 0).unwrap_or(99);
            let tw = read_be_u32(blk, 4).unwrap_or(0);
            let th = read_be_u32(blk, 8).unwrap_or(0);
            let payload = &blk[28..];
            if fmt == 1 && payload.len() > 4 && payload[0] == 0xFF && payload[1] == 0xD8 && res_id == 1036 {
                return Some((encode_base64_with_prefix("data:image/jpeg;base64,", payload), tw, th));
            }
            if fmt == 0 && tw > 0 && th > 0 && tw <= 4096 && th <= 4096 {
                let width_bytes = read_be_u32(blk, 12).unwrap_or(0) as usize;
                let row_stride = if width_bytes > 0 {
                    width_bytes
                } else {
                    ((tw as usize).saturating_mul(24).saturating_add(31) / 32).saturating_mul(4)
                };
                if row_stride.checked_mul(th as usize).is_some_and(|need| need <= payload.len()) {
                    let mut rgba = vec![255u8; (tw as usize) * (th as usize) * 4];
                    for y in 0..th as usize {
                        let sr = &payload[y * row_stride..(y + 1) * row_stride];
                        let dr = &mut rgba[y * (tw as usize) * 4..(y + 1) * (tw as usize) * 4];
                        for x in 0..tw as usize {
                            if x * 3 + 2 < row_stride {
                                if res_id == 1033 {
                                    dr[x * 4] = sr[x * 3 + 2];
                                    dr[x * 4 + 1] = sr[x * 3 + 1];
                                    dr[x * 4 + 2] = sr[x * 3];
                                } else {
                                    dr[x * 4] = sr[x * 3];
                                    dr[x * 4 + 1] = sr[x * 3 + 1];
                                    dr[x * 4 + 2] = sr[x * 3 + 2];
                                }
                            }
                        }
                    }
                    if let Some(png) = encode_rgba_to_png_bytes(&rgba, tw, th) {
                        return Some((encode_base64_with_prefix("data:image/png;base64,", &png), tw, th));
                    }
                }
            }
        }
        let padded_block = block_len.checked_add(1)? & !1;
        pos = data_off.checked_add(padded_block)?;
    }
    None
}

/// Safely decode PSD/PSB bytes into `DesignImagePreviewResult` JSON (without Shell fallback).
pub fn extract_psd_preview_json(raw: &[u8], max_dim: u32, prefix_only: bool) -> Option<String> {
    if raw.len() < 26 || &raw[0..4] != b"8BPS" {
        return None;
    }
    let version = read_be_u16(raw, 4)?;
    if version != 1 && version != 2 {
        return None;
    }
    let channels = read_be_u16(raw, 12)?;
    let height = read_be_u32(raw, 14)?;
    let width = read_be_u32(raw, 18)?;
    let depth = read_be_u16(raw, 22)?;
    let color_mode = read_be_u16(raw, 24)?;
    if channels == 0 || channels > 64 || width == 0 || height == 0 || width > 300_000 || height > 300_000 {
        return None;
    }

    let format_label = if version == 2 { "PSB" } else { "PSD" };
    let mut meta = format!("{width}×{height} · {}/{depth}", psd_color_mode_label(color_mode));
    let mut layer_count = 0u32;
    let mut has_merged_alpha = false;
    let mut ok = false;
    let mut is_snapshot = false;
    let mut data_uri = String::new();
    let mut thumb_w = 0u32;
    let mut thumb_h = 0u32;

    let mut cursor = 26usize;
    let color_mode_len = read_be_u32(raw, cursor)? as usize;
    cursor = cursor.checked_add(4)?;
    let color_end = cursor.checked_add(color_mode_len)?;
    let palette = if color_mode == 2 && color_mode_len >= 768 {
        raw.get(cursor..color_end)
    } else {
        None
    };
    if color_end > raw.len() {
        return None;
    }
    cursor = color_end;

    let img_res_len = read_be_u32(raw, cursor)? as usize;
    cursor = cursor.checked_add(4)?;
    let img_res_start = cursor;
    let img_res_avail = img_res_len.min(raw.len().saturating_sub(img_res_start));
    let img_res_slice = raw.get(img_res_start..img_res_start + img_res_avail).unwrap_or(&[]);

    if !prefix_only && cursor.checked_add(img_res_len).is_some_and(|e| e <= raw.len()) {
        cursor += img_res_len;
        let len_field = if version == 2 { 8usize } else { 4usize };
        if cursor.checked_add(len_field).is_some_and(|e| e <= raw.len()) {
            let layer_mask_len = if version == 2 {
                read_be_u64(raw, cursor)?
            } else {
                read_be_u32(raw, cursor)? as u64
            };
            cursor += len_field;

            if layer_mask_len >= (len_field as u64 + 2)
                && cursor.checked_add(len_field + 2).is_some_and(|e| e <= raw.len())
            {
                let layer_info_len = if version == 2 {
                    read_be_u64(raw, cursor).unwrap_or(0)
                } else {
                    read_be_u32(raw, cursor).unwrap_or(0) as u64
                };
                if layer_info_len >= 2 {
                    let raw_cnt = read_be_i16(raw, cursor + len_field).unwrap_or(0);
                    if raw_cnt < 0 {
                        layer_count = (-(raw_cnt as i32)) as u32;
                        has_merged_alpha = true;
                    } else {
                        layer_count = raw_cnt as u32;
                    }
                }
            }
            if layer_count > 0 {
                meta.push_str(&format!(" · {layer_count} layers"));
            }

            if let Some(lm_len) = usize::try_from(layer_mask_len).ok() {
                if lm_len <= raw.len().saturating_sub(cursor) {
                    cursor += lm_len;
                    if let Some(compression) = read_be_u16(raw, cursor) {
                        cursor += 2;
                        let supported_depth = depth == 8 || depth == 16;
                        let needed_channels = match color_mode {
                            1 => Some(if channels >= 2 && has_merged_alpha { 2 } else { 1 }),
                            2 if palette.is_some() => Some(1),
                            3 if channels >= 3 => Some(if channels >= 4 && has_merged_alpha { 4 } else { 3 }),
                            4 if channels >= 4 => Some(if channels >= 5 && has_merged_alpha { 5 } else { 4 }),
                            _ => None,
                        };
                        if supported_depth && (compression == 0 || compression == 1) {
                            if let Some(needed) = needed_channels {
                                if let Some(png) = decode_psd_composite(
                                    raw,
                                    cursor,
                                    version,
                                    channels,
                                    needed,
                                    width,
                                    height,
                                    depth,
                                    color_mode,
                                    palette,
                                    compression,
                                    max_dim.clamp(256, 4096),
                                ) {
                                    ok = true;
                                    data_uri = encode_base64_with_prefix("data:image/png;base64,", &png);
                                }
                            }
                        }
                    }
                }
            }
        }
    }

    if !ok && !img_res_slice.is_empty() {
        if let Some((uri, tw, th)) = extract_psd_thumbnail_resource(img_res_slice) {
            ok = true;
            is_snapshot = true;
            data_uri = uri;
            thumb_w = tw;
            thumb_h = th;
        }
    }

    let mut j = JsonBuf::with_capacity(data_uri.len() + 256);
    j.raw("{\"ok\":");
    j.push_bool(ok);
    j.raw(",\"isSnapshot\":");
    j.push_bool(is_snapshot);
    j.raw(",\"width\":");
    j.push_u32(width);
    j.raw(",\"height\":");
    j.push_u32(height);
    j.raw(",\"thumbWidth\":");
    j.push_u32(thumb_w);
    j.raw(",\"thumbHeight\":");
    j.push_u32(thumb_h);
    j.raw(",\"layerCount\":");
    j.push_u32(layer_count);
    j.raw(",\"formatLabel\":");
    j.push_str_escaped(format_label);
    j.raw(",\"metaSummary\":");
    j.push_str_escaped(&meta);
    j.raw(",\"dataUri\":");
    j.push_str_escaped(&data_uri);
    j.raw("}");
    Some(j.into_string())
}

#[allow(clippy::too_many_arguments)]
fn decode_psd_composite(
    raw: &[u8],
    data_start: usize,
    version: u16,
    total_channels: u16,
    needed_channels: u16,
    width: u32,
    height: u32,
    depth: u16,
    color_mode: u16,
    palette: Option<&[u8]>,
    compression: u16,
    clamped_max: u32,
) -> Option<Vec<u8>> {
    let max_side = width.max(height);
    let (out_w, out_h) = if max_side > clamped_max {
        let scale = (clamped_max as f64) / (max_side as f64);
        (
            ((width as f64 * scale).round() as u32).max(1),
            ((height as f64 * scale).round() as u32).max(1),
        )
    } else {
        (width, height)
    };

    let src_x: Vec<usize> = (0..out_w)
        .map(|ox| ((ox as u64 * width as u64) / out_w as u64).min((width - 1) as u64) as usize)
        .collect();
    let src_y: Vec<usize> = (0..out_h)
        .map(|oy| ((oy as u64 * height as u64) / out_h as u64).min((height - 1) as u64) as usize)
        .collect();

    let bps = if depth == 16 { 2usize } else { 1usize };
    let row_bytes = (width as usize).checked_mul(bps)?;
    let out_pixels = (out_w as usize).checked_mul(out_h as usize)?;
    let mut planes = vec![vec![0u8; out_pixels]; needed_channels as usize];

    if compression == 0 {
        let req = (needed_channels as u64)
            .checked_mul(height as u64)?
            .checked_mul(row_bytes as u64)?;
        if req > raw.len().saturating_sub(data_start) as u64 {
            return None;
        }
        for ch in 0..needed_channels as usize {
            let ch_base = data_start + ch * (height as usize) * row_bytes;
            for oy in 0..out_h as usize {
                let srow = raw.get(ch_base + src_y[oy] * row_bytes..ch_base + (src_y[oy] + 1) * row_bytes)?;
                let drow = &mut planes[ch][oy * (out_w as usize)..(oy + 1) * (out_w as usize)];
                for ox in 0..out_w as usize {
                    drow[ox] = srow[src_x[ox] * bps];
                }
            }
        }
    } else {
        let elem_bytes = if version == 2 { 4usize } else { 2usize };
        let total_rows = (total_channels as u64).checked_mul(height as u64)?;
        if total_rows > 8_000_000 {
            return None;
        }
        let table_bytes = usize::try_from(total_rows.checked_mul(elem_bytes as u64)?).ok()?;
        let table_end = data_start.checked_add(table_bytes)?;
        if table_end > raw.len() {
            return None;
        }
        let mut data_pos = table_end;
        let mut row_buf = vec![0u8; row_bytes];
        for ch in 0..needed_channels as usize {
            let mut next_oy = 0usize;
            for y in 0..height as usize {
                let tidx = data_start + (ch * (height as usize) + y) * elem_bytes;
                let comp_len = if version == 2 {
                    read_be_u32(raw, tidx)? as usize
                } else {
                    read_be_u16(raw, tidx)? as usize
                };
                let comp_end = data_pos.checked_add(comp_len)?;
                let comp_slice = raw.get(data_pos..comp_end)?;
                if next_oy < out_h as usize && src_y[next_oy] == y {
                    decode_packbits_row(comp_slice, &mut row_buf);
                    while next_oy < out_h as usize && src_y[next_oy] == y {
                        let drow = &mut planes[ch][next_oy * (out_w as usize)..(next_oy + 1) * (out_w as usize)];
                        for ox in 0..out_w as usize {
                            drow[ox] = row_buf[src_x[ox] * bps];
                        }
                        next_oy += 1;
                    }
                }
                data_pos = comp_end;
            }
        }
    }

    let mut rgba = vec![255u8; out_pixels.checked_mul(4)?];
    match color_mode {
        1 => {
            for i in 0..out_pixels {
                let g = planes[0][i];
                rgba[i * 4] = g;
                rgba[i * 4 + 1] = g;
                rgba[i * 4 + 2] = g;
                rgba[i * 4 + 3] = if needed_channels >= 2 { planes[1][i] } else { 255 };
            }
        }
        2 => {
            let pal = palette?;
            for i in 0..out_pixels {
                let idx = planes[0][i] as usize;
                rgba[i * 4] = pal[idx];
                rgba[i * 4 + 1] = pal[256 + idx];
                rgba[i * 4 + 2] = pal[512 + idx];
            }
        }
        3 => {
            for i in 0..out_pixels {
                rgba[i * 4] = planes[0][i];
                rgba[i * 4 + 1] = planes[1][i];
                rgba[i * 4 + 2] = planes[2][i];
                rgba[i * 4 + 3] = if needed_channels >= 4 { planes[3][i] } else { 255 };
            }
        }
        4 => {
            for i in 0..out_pixels {
                let c = planes[0][i] as u32;
                let m = planes[1][i] as u32;
                let yv = planes[2][i] as u32;
                let k = planes[3][i] as u32;
                rgba[i * 4] = ((c * k + 127) / 255) as u8;
                rgba[i * 4 + 1] = ((m * k + 127) / 255) as u8;
                rgba[i * 4 + 2] = ((yv * k + 127) / 255) as u8;
                rgba[i * 4 + 3] = if needed_channels >= 5 { planes[4][i] } else { 255 };
            }
        }
        _ => return None,
    }
    encode_rgba_to_png_bytes(&rgba, out_w, out_h)
}

/// Validate a PNG header and return `(width, height)`.
pub fn parse_png_dimensions(data: &[u8]) -> Option<(u32, u32)> {
    if data.len() < 24 || data.get(0..8) != Some(&PNG_SIG) || data.get(12..16) != Some(b"IHDR") {
        return None;
    }
    let w = read_be_u32(data, 16)?;
    let h = read_be_u32(data, 20)?;
    (w > 0 && h > 0 && w <= 32_768 && h <= 32_768).then_some((w, h))
}

/// Validate an embedded PNG span starting at `start` (`IHDR` .. `IEND`), returning `(span_len, w, h)`.
pub fn find_valid_embedded_png_span(data: &[u8], start: usize) -> Option<(usize, u32, u32)> {
    let slice = data.get(start..)?;
    let (w, h) = parse_png_dimensions(slice)?;
    let mut pos = 8usize;
    while let Some(chunk_len) = read_be_u32(slice, pos) {
        let chunk_type = slice.get(pos + 4..pos + 8)?;
        if !chunk_type.iter().all(|b| b.is_ascii_alphabetic()) {
            return None;
        }
        let next = pos
            .checked_add(12)?
            .checked_add(chunk_len as usize)?;
        if next > slice.len() {
            return None;
        }
        if chunk_type == b"IEND" && chunk_len == 0 {
            return Some((next, w, h));
        }
        pos = next;
    }
    None
}

/// Scan a raw CAD/3D binary buffer for the largest valid embedded PNG snapshot.
/// Returns `(offset, len, width, height)`.
pub fn scan_best_embedded_png(raw: &[u8]) -> Option<(usize, usize, u32, u32)> {
    let mut best: Option<(usize, usize, u32, u32)> = None;
    let mut best_area = 0u64;
    let mut pos = 0usize;
    while pos.saturating_add(33) <= raw.len() {
        let Some(hit) = find_bytes(raw, &PNG_SIG, pos) else {
            break;
        };
        if let Some((span_len, w, h)) = find_valid_embedded_png_span(raw, hit) {
            let area = (w as u64) * (h as u64);
            if area > best_area {
                best_area = area;
                best = Some((hit, span_len, w, h));
            }
            pos = hit.saturating_add(span_len);
        } else {
            pos = hit.saturating_add(8);
        }
    }
    best
}

/// Parse AutoCAD DWG version tag & sentinel preview directory inside `preview_buf` (which begins at `read_start`).
/// Returns `(format_label, entries)` where each entry is `(code, local_offset, size)`.
pub fn parse_dwg_preview_directory(
    header: &[u8],
    preview_buf: &[u8],
    read_start: u64,
) -> Option<(String, Vec<(u8, usize, usize)>)> {
    if header.len() < 24 || header[0] != b'A' || header[1] != b'C' {
        return None;
    }
    let ver6 = std::str::from_utf8(&header[0..6]).unwrap_or("");
    let label = match ver6 {
        "AC1012" => "AutoCAD R13".to_string(),
        "AC1014" => "AutoCAD R14".to_string(),
        "AC1015" => "AutoCAD 2000".to_string(),
        "AC1018" => "AutoCAD 2004".to_string(),
        "AC1021" => "AutoCAD 2007".to_string(),
        "AC1024" => "AutoCAD 2010".to_string(),
        "AC1027" => "AutoCAD 2013".to_string(),
        "AC1032" => "AutoCAD 2018+ / TArch".to_string(),
        v if v.len() == 6 && v.starts_with("AC10") => format!("AutoCAD ({v})"),
        _ => "AutoCAD DWG".to_string(),
    };
    let mut entries = Vec::new();
    let Some(sentinel_local) = find_bytes(preview_buf, &DWG_SENTINEL, 0) else {
        return Some((label, entries));
    };
    let Some(&num_entries) = preview_buf.get(sentinel_local + 20) else {
        return Some((label, entries));
    };
    let sentinel_abs = read_start.saturating_add(sentinel_local as u64);
    let mut dir_pos = sentinel_local + 21;
    for _ in 0..num_entries {
        if dir_pos.saturating_add(9) > preview_buf.len() {
            break;
        }
        let code = preview_buf[dir_pos];
        let entry_start = read_le_u32(preview_buf, dir_pos + 1).unwrap_or(0) as u64;
        let entry_size = read_le_u32(preview_buf, dir_pos + 5).unwrap_or(0) as usize;
        dir_pos += 9;
        if entry_size < 16 || entry_size > preview_buf.len() {
            continue;
        }
        let local_off = if entry_start >= read_start {
            let rel = usize::try_from(entry_start - read_start).ok();
            rel.filter(|&o| o.checked_add(entry_size).is_some_and(|e| e <= preview_buf.len()))
        } else if entry_start < sentinel_abs {
            sentinel_local
                .checked_add(entry_start as usize)
                .filter(|&o| o.checked_add(entry_size).is_some_and(|e| e <= preview_buf.len()))
        } else {
            None
        };
        if let Some(off) = local_off {
            entries.push((code, off, entry_size));
        }
    }
    Some((label, entries))
}

/// Extract ordered preview image payloads from a modern CorelDRAW ZIP `.cdr` container.
/// Returns `Vec<(is_png, raw_bytes)>` capped at 12 pages.
pub fn extract_cdr_zip_images(raw: &[u8]) -> Option<Vec<(bool, Vec<u8>)>> {
    let zip = MemoryZip::open(raw, 65_536)?;
    let mut numbered: BTreeMap<i32, (usize, bool)> = BTreeMap::new();
    let mut fallbacks: Vec<usize> = Vec::new();
    for (i, e) in zip.entries.iter().enumerate() {
        let ln = &e.lower_name;
        let is_png = ln.ends_with(".png");
        let is_bmp = ln.ends_with(".bmp");
        if !is_png && !is_bmp {
            continue;
        }
        let base = ln.rsplit('/').next().unwrap_or(ln);
        let stem = &base[..base.len() - 4];
        if let Some(num_s) = stem.strip_prefix("page") {
            if ln.starts_with("previews/") || ln.starts_with("metadata/thumbnails/") {
                if let Ok(page_no) = num_s.parse::<i32>() {
                    if page_no > 0 {
                        let replace = match numbered.get(&page_no) {
                            None => true,
                            Some(&(_, prev_png)) => !prev_png && is_png,
                        };
                        if replace {
                            numbered.insert(page_no, (i, is_png));
                        }
                        continue;
                    }
                }
            }
        }
        if ln == "previews/thumbnail.png"
            || ln == "metadata/thumbnails/thumbnail.bmp"
            || ln.starts_with("previews/")
            || ln.starts_with("metadata/")
        {
            fallbacks.push(i);
        }
    }

    let mut out = Vec::new();
    for (_, (idx, is_png)) in numbered.into_iter().take(12) {
        if let Some(bytes) = zip.extract_entry_bounded(&zip.entries[idx], 16 * 1024 * 1024) {
            if bytes.len() >= 16 {
                out.push((is_png, bytes));
            }
        }
    }
    if out.is_empty() {
        for idx in fallbacks {
            let is_png = zip.entries[idx].lower_name.ends_with(".png");
            if let Some(bytes) = zip.extract_entry_bounded(&zip.entries[idx], 16 * 1024 * 1024) {
                if bytes.len() >= 16 {
                    out.push((is_png, bytes));
                    break;
                }
            }
        }
    }
    (!out.is_empty()).then_some(out)
}

/// Recursively locate a `DISP` bitmap chunk payload inside a legacy RIFF CDR file.
/// Returns `(payload_offset, payload_len)` pointing at the start of the `DISP` chunk body.
pub fn find_riff_disp_chunk(data: &[u8]) -> Option<(usize, usize)> {
    if data.len() < 12 || &data[0..4] != b"RIFF" {
        return None;
    }
    let is_cdr = &data[8..11] == b"CDR" || &data[8..11] == b"cdr";
    if !is_cdr {
        return None;
    }
    fn scan(data: &[u8], off: usize, end: usize, depth: u32) -> Option<(usize, usize)> {
        if depth > 8 || end > data.len() {
            return None;
        }
        let mut pos = off;
        while pos.saturating_add(8) <= end {
            let tag = &data[pos..pos + 4];
            let chunk_len = read_le_u32(data, pos + 4)? as usize;
            let payload_pos = pos + 8;
            let payload_end = payload_pos.checked_add(chunk_len)?;
            if payload_end > end {
                break;
            }
            if (tag == b"RIFF" || tag == b"LIST") && chunk_len >= 4 {
                if let Some(hit) = scan(data, payload_pos + 4, payload_end, depth + 1) {
                    return Some(hit);
                }
            } else if tag == b"DISP" && chunk_len > 40 {
                return Some((payload_pos, chunk_len));
            }
            let padded = chunk_len.checked_add(1)? & !1;
            pos = payload_pos.checked_add(padded)?;
        }
        None
    }
    scan(data, 12, data.len(), 0)
}

/// Clean AutoCAD MTEXT formatting codes into readable UTF-8 text.
pub fn clean_dxf_mtext(raw: &str) -> String {
    let bytes = raw.as_bytes();
    let mut out = String::with_capacity(raw.len());
    let mut i = 0usize;
    while i < bytes.len() {
        let c = bytes[i];
        if c == b'{' || c == b'}' {
            i += 1;
            continue;
        }
        if c == b'\\' && i + 1 < bytes.len() {
            let cmd = bytes[i + 1];
            if matches!(cmd, b'\\' | b'{' | b'}') {
                out.push(cmd as char);
                i += 2;
                continue;
            }
            if cmd == b'P' {
                out.push('\n');
                i += 2;
                continue;
            }
            if cmd == b'~' {
                out.push(' ');
                i += 2;
                continue;
            }
            if matches!(cmd, b'L' | b'l' | b'O' | b'o' | b'K' | b'k') {
                i += 2;
                continue;
            }
            if cmd == b'S' {
                if let Some(semi) = find_bytes(bytes, b";", i + 2) {
                    for &sb in &bytes[i + 2..semi] {
                        out.push(if sb == b'^' { '/' } else { sb as char });
                    }
                    i = semi + 1;
                    continue;
                }
            }
            if matches!(cmd, b'f' | b'F' | b'C' | b'c' | b'H' | b'W' | b'Q' | b'T' | b'A' | b'p') {
                if let Some(semi) = find_bytes(bytes, b";", i + 2) {
                    if semi - i <= 96 {
                        i = semi + 1;
                        continue;
                    }
                }
            }
        }
        let ch = raw[i..].chars().next().unwrap_or('\u{FFFD}');
        out.push(ch);
        i += ch.len_utf8();
    }
    out
}

/// Convert AutoCAD Color Index (ACI) to `#RRGGBB` hex string and `adaptive_default` flag.
pub fn aci_color_to_hex(aci: i32) -> (String, bool) {
    let a = aci.abs();
    if a == 0 || a == 7 || a >= 256 {
        return ("#F8FAFC".to_string(), true);
    }
    match a {
        1 => return ("#FF3B30".to_string(), false),
        2 => return ("#FACC15".to_string(), false),
        3 => return ("#22C55E".to_string(), false),
        4 => return ("#06B6D4".to_string(), false),
        5 => return ("#3B82F6".to_string(), false),
        6 => return ("#EC4899".to_string(), false),
        8 => return ("#94A3B8".to_string(), false),
        9 => return ("#CBD5E1".to_string(), false),
        250..=255 => {
            let v = 51 + (a - 250) * 38;
            return (format!("#{v:02X}{v:02X}{v:02X}"), false);
        }
        _ => {}
    }
    let hue_idx = (a - 10) / 10;
    let tone = (a - 10) % 10;
    let hue = ((hue_idx as f64) * 15.0) % 360.0;
    let sat = if (tone & 1) != 0 { 0.55 } else { 0.92 };
    let val = 1.0 - ((tone / 2) as f64) * 0.14;
    let c = val * sat;
    let x = c * (1.0 - (((hue / 60.0) % 2.0) - 1.0).abs());
    let m = val - c;
    let (r1, g1, b1) = if hue < 60.0 {
        (c, x, 0.0)
    } else if hue < 120.0 {
        (x, c, 0.0)
    } else if hue < 180.0 {
        (0.0, c, x)
    } else if hue < 240.0 {
        (0.0, x, c)
    } else if hue < 300.0 {
        (x, 0.0, c)
    } else {
        (c, 0.0, x)
    };
    let r = ((r1 + m) * 255.0).round().clamp(0.0, 255.0) as u8;
    let g = ((g1 + m) * 255.0).round().clamp(0.0, 255.0) as u8;
    let b = ((b1 + m) * 255.0).round().clamp(0.0, 255.0) as u8;
    (format!("#{r:02X}{g:02X}{b:02X}"), false)
}

/// Parsed & normalized 3D mesh ready for direct C++ float buffer transfer.
pub struct ParsedMesh {
    pub ok: bool,
    pub truncated: bool,
    pub is_binary: bool,
    pub format_label: &'static str,
    pub total_triangles: u32,
    pub sampled_triangles: u32,
    pub dimensions: [f64; 3],
    pub positions: Vec<f32>,
}

fn is_likely_binary_stl(raw: &[u8]) -> bool {
    if raw.len() < 84 {
        return false;
    }
    let tri_count = read_le_u32(raw, 80).unwrap_or(0) as u64;
    if tri_count == 0 || tri_count > 50_000_000 {
        return false;
    }
    let expected = 84u64.saturating_add(tri_count.saturating_mul(50));
    if expected == raw.len() as u64 {
        return true;
    }
    if expected <= raw.len() as u64 {
        let check_end = raw.len().min(512);
        return raw[84..check_end].contains(&0);
    }
    false
}

fn finalize_mesh(
    tris: Vec<[f32; 9]>,
    max_triangles: usize,
    is_binary: bool,
    format_label: &'static str,
) -> ParsedMesh {
    if tris.is_empty() {
        return ParsedMesh {
            ok: false,
            truncated: false,
            is_binary,
            format_label,
            total_triangles: 0,
            sampled_triangles: 0,
            dimensions: [0.0; 3],
            positions: Vec::new(),
        };
    }
    let mut min_v = [f64::INFINITY; 3];
    let mut max_v = [f64::NEG_INFINITY; 3];
    for t in &tris {
        for v in 0..3 {
            for c in 0..3 {
                let x = t[v * 3 + c] as f64;
                if x < min_v[c] {
                    min_v[c] = x;
                }
                if x > max_v[c] {
                    max_v[c] = x;
                }
            }
        }
    }
    let dims = [
        (max_v[0] - min_v[0]).max(0.0),
        (max_v[1] - min_v[1]).max(0.0),
        (max_v[2] - min_v[2]).max(0.0),
    ];
    let center = [
        0.5 * (min_v[0] + max_v[0]),
        0.5 * (min_v[1] + max_v[1]),
        0.5 * (min_v[2] + max_v[2]),
    ];
    let max_span = dims[0].max(dims[1]).max(dims[2]).max(1e-6);
    let scale = 2.0 / max_span;

    let cap = max_triangles.max(1);
    let total = tris.len();
    let truncated = total > cap;
    let sampled = total.min(cap);
    let mut positions = Vec::with_capacity(sampled * 9);

    for i in 0..sampled {
        let src_idx = if truncated {
            ((i as u64 * total as u64) / sampled as u64) as usize
        } else {
            i
        };
        let t = &tris[src_idx.min(total - 1)];
        for v in 0..3 {
            for c in 0..3 {
                let norm = ((t[v * 3 + c] as f64) - center[c]) * scale;
                positions.push(norm as f32);
            }
        }
    }

    ParsedMesh {
        ok: true,
        truncated,
        is_binary,
        format_label,
        total_triangles: total as u32,
        sampled_triangles: sampled as u32,
        dimensions: dims,
        positions,
    }
}

/// Parse binary/ASCII `.stl` or Wavefront `.obj` bytes safely with uniform sampling & normalization.
pub fn parse_3d_mesh(raw: &[u8], lower_ext: &str, max_triangles: usize) -> Option<ParsedMesh> {
    if raw.len() < 12 {
        return None;
    }
    if lower_ext == "stl" {
        if is_likely_binary_stl(raw) {
            let tri_count = read_le_u32(raw, 80)? as usize;
            let avail = tri_count.min((raw.len() - 84) / 50);
            let mut tris = Vec::with_capacity(avail.min(2_000_000));
            for i in 0..avail.min(2_000_000) {
                let rec = 84 + i * 50;
                let mut t = [0f32; 9];
                let mut valid = true;
                for k in 0..9 {
                    let val = read_le_f32(raw, rec + 12 + k * 4).unwrap_or(f32::NAN);
                    if !val.is_finite() {
                        valid = false;
                        break;
                    }
                    t[k] = val;
                }
                if valid {
                    tris.push(t);
                }
            }
            return Some(finalize_mesh(tris, max_triangles, true, "STL (Binary)"));
        }

        let text = String::from_utf8_lossy(raw);
        let mut tris = Vec::new();
        let mut cur = [0f32; 9];
        let mut v_idx = 0usize;
        for line in text.lines() {
            let trimmed = line.trim_start();
            if trimmed.len() >= 7 && trimmed[..6].eq_ignore_ascii_case("vertex") && trimmed.as_bytes()[6].is_ascii_whitespace() {
                let mut coords = [0f32; 3];
                let mut ok = true;
                let mut parts = trimmed[6..].split_ascii_whitespace();
                for slot in &mut coords {
                    match parts.next().and_then(|s| s.parse::<f64>().ok()) {
                        Some(v) if v.is_finite() => *slot = v as f32,
                        _ => {
                            ok = false;
                            break;
                        }
                    }
                }
                if ok {
                    cur[v_idx * 3] = coords[0];
                    cur[v_idx * 3 + 1] = coords[1];
                    cur[v_idx * 3 + 2] = coords[2];
                    v_idx += 1;
                    if v_idx == 3 {
                        tris.push(cur);
                        v_idx = 0;
                        if tris.len() >= 2_000_000 {
                            break;
                        }
                    }
                }
            }
        }
        return Some(finalize_mesh(tris, max_triangles, false, "STL (ASCII)"));
    }

    if lower_ext == "obj" {
        let text = String::from_utf8_lossy(raw);
        let mut verts: Vec<[f32; 3]> = Vec::new();
        let mut tris: Vec<[f32; 9]> = Vec::new();
        let mut face: Vec<usize> = Vec::new();
        for line in text.lines() {
            let t = line.trim_start();
            if t.len() < 3 || t.starts_with('#') {
                continue;
            }
            let b = t.as_bytes();
            if b[0] == b'v' && b[1].is_ascii_whitespace() {
                let mut parts = t[2..].split_ascii_whitespace();
                if let (Some(x), Some(y), Some(z)) = (
                    parts.next().and_then(|s| s.parse::<f64>().ok()),
                    parts.next().and_then(|s| s.parse::<f64>().ok()),
                    parts.next().and_then(|s| s.parse::<f64>().ok()),
                ) {
                    if x.is_finite() && y.is_finite() && z.is_finite() && verts.len() < 4_000_000 {
                        verts.push([x as f32, y as f32, z as f32]);
                    }
                }
            } else if b[0] == b'f' && b[1].is_ascii_whitespace() {
                face.clear();
                for tok in t[2..].split_ascii_whitespace() {
                    if tok.starts_with('#') {
                        break;
                    }
                    let vpart = tok.split('/').next().unwrap_or("");
                    if let Ok(idx) = vpart.parse::<isize>() {
                        if idx != 0 {
                            let resolved = if idx > 0 {
                                idx - 1
                            } else {
                                verts.len() as isize + idx
                            };
                            if resolved >= 0 && (resolved as usize) < verts.len() {
                                face.push(resolved as usize);
                            }
                        }
                    }
                }
                if face.len() >= 3 {
                    let v0 = verts[face[0]];
                    for k in 1..face.len() - 1 {
                        if tris.len() >= 2_000_000 {
                            break;
                        }
                        let v1 = verts[face[k]];
                        let v2 = verts[face[k + 1]];
                        tris.push([v0[0], v0[1], v0[2], v1[0], v1[1], v1[2], v2[0], v2[1], v2[2]]);
                    }
                }
            }
        }
        return Some(finalize_mesh(tris, max_triangles, false, "Wavefront OBJ"));
    }

    None
}
