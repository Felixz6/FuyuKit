#![forbid(unsafe_code)]

//! Safe bounded binary readers, writers, CRC32, Base64, and date/time formatting helpers.

#[inline]
pub fn read_le_u16(data: &[u8], off: usize) -> Option<u16> {
    let s = data.get(off..off.checked_add(2)?)?;
    Some(u16::from_le_bytes([s[0], s[1]]))
}

#[inline]
pub fn read_le_u32(data: &[u8], off: usize) -> Option<u32> {
    let s = data.get(off..off.checked_add(4)?)?;
    Some(u32::from_le_bytes([s[0], s[1], s[2], s[3]]))
}

#[inline]
pub fn read_le_i32(data: &[u8], off: usize) -> Option<i32> {
    read_le_u32(data, off).map(|v| v as i32)
}

#[inline]
pub fn read_le_u64(data: &[u8], off: usize) -> Option<u64> {
    let s = data.get(off..off.checked_add(8)?)?;
    Some(u64::from_le_bytes([
        s[0], s[1], s[2], s[3], s[4], s[5], s[6], s[7],
    ]))
}

#[inline]
pub fn read_le_f32(data: &[u8], off: usize) -> Option<f32> {
    read_le_u32(data, off).map(f32::from_bits)
}

#[inline]
pub fn read_be_u16(data: &[u8], off: usize) -> Option<u16> {
    let s = data.get(off..off.checked_add(2)?)?;
    Some(u16::from_be_bytes([s[0], s[1]]))
}

#[inline]
pub fn read_be_i16(data: &[u8], off: usize) -> Option<i16> {
    read_be_u16(data, off).map(|v| v as i16)
}

#[inline]
pub fn read_be_u32(data: &[u8], off: usize) -> Option<u32> {
    let s = data.get(off..off.checked_add(4)?)?;
    Some(u32::from_be_bytes([s[0], s[1], s[2], s[3]]))
}

#[inline]
pub fn read_be_i32(data: &[u8], off: usize) -> Option<i32> {
    read_be_u32(data, off).map(|v| v as i32)
}

#[inline]
pub fn read_be_u64(data: &[u8], off: usize) -> Option<u64> {
    let s = data.get(off..off.checked_add(8)?)?;
    Some(u64::from_be_bytes([
        s[0], s[1], s[2], s[3], s[4], s[5], s[6], s[7],
    ]))
}

#[inline]
pub fn write_be_u32(dst: &mut [u8], off: usize, v: u32) -> bool {
    if let Some(end) = off.checked_add(4) {
        if let Some(slice) = dst.get_mut(off..end) {
            slice.copy_from_slice(&v.to_be_bytes());
            return true;
        }
    }
    false
}

#[inline]
pub fn write_le_u16(dst: &mut [u8], off: usize, v: u16) -> bool {
    if let Some(end) = off.checked_add(2) {
        if let Some(slice) = dst.get_mut(off..end) {
            slice.copy_from_slice(&v.to_le_bytes());
            return true;
        }
    }
    false
}

#[inline]
pub fn write_le_u32(dst: &mut [u8], off: usize, v: u32) -> bool {
    if let Some(end) = off.checked_add(4) {
        if let Some(slice) = dst.get_mut(off..end) {
            slice.copy_from_slice(&v.to_le_bytes());
            return true;
        }
    }
    false
}

/// Find first occurrence of `needle` inside `haystack[start..]`.
#[inline]
pub fn find_bytes(haystack: &[u8], needle: &[u8], start: usize) -> Option<usize> {
    if needle.is_empty() {
        return (start <= haystack.len()).then_some(start);
    }
    let slice = haystack.get(start..)?;
    if needle.len() > slice.len() {
        return None;
    }
    let first = needle[0];
    let limit = slice.len() - needle.len();
    let mut i = 0;
    while i <= limit {
        if let Some(rel) = slice[i..=limit].iter().position(|&b| b == first) {
            let pos = i + rel;
            if &slice[pos..pos + needle.len()] == needle {
                return Some(start + pos);
            }
            i = pos + 1;
        } else {
            break;
        }
    }
    None
}

/// Decode UTF-16BE bytes into a UTF-8 `String`, trimming trailing NULs.
pub fn decode_utf16be_to_string(data: &[u8]) -> String {
    if data.len() < 2 {
        return String::new();
    }
    let mut units = Vec::with_capacity(data.len() / 2);
    for chunk in data.chunks_exact(2) {
        units.push(u16::from_be_bytes([chunk[0], chunk[1]]));
    }
    while units.last() == Some(&0) {
        units.pop();
    }
    String::from_utf16_lossy(&units)
}

/// Standard IEEE 802.3 CRC-32 checksum (matches zlib `crc32`).
pub fn crc32_update(mut crc: u32, data: &[u8]) -> u32 {
    crc = !crc;
    for &b in data {
        crc ^= b as u32;
        for _ in 0..8 {
            let mask = (crc & 1).wrapping_neg();
            crc = (crc >> 1) ^ (0xEDB8_8320u32 & mask);
        }
    }
    !crc
}

pub fn crc32(data: &[u8]) -> u32 {
    crc32_update(0, data)
}

/// RFC 4648 Base64 encoding with an optional prefix (e.g. `data:image/png;base64,`).
pub fn encode_base64_with_prefix(prefix: &str, data: &[u8]) -> String {
    const TABLE: &[u8; 64] = b"ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    let encoded_len = data.len().div_ceil(3).saturating_mul(4);
    let mut out = String::with_capacity(prefix.len().saturating_add(encoded_len));
    out.push_str(prefix);

    let mut i = 0;
    while i + 3 <= data.len() {
        let v = ((data[i] as u32) << 16) | ((data[i + 1] as u32) << 8) | (data[i + 2] as u32);
        out.push(TABLE[((v >> 18) & 0x3F) as usize] as char);
        out.push(TABLE[((v >> 12) & 0x3F) as usize] as char);
        out.push(TABLE[((v >> 6) & 0x3F) as usize] as char);
        out.push(TABLE[(v & 0x3F) as usize] as char);
        i += 3;
    }
    match data.len() - i {
        1 => {
            let v = (data[i] as u32) << 16;
            out.push(TABLE[((v >> 18) & 0x3F) as usize] as char);
            out.push(TABLE[((v >> 12) & 0x3F) as usize] as char);
            out.push('=');
            out.push('=');
        }
        2 => {
            let v = ((data[i] as u32) << 16) | ((data[i + 1] as u32) << 8);
            out.push(TABLE[((v >> 18) & 0x3F) as usize] as char);
            out.push(TABLE[((v >> 12) & 0x3F) as usize] as char);
            out.push(TABLE[((v >> 6) & 0x3F) as usize] as char);
            out.push('=');
        }
        _ => {}
    }
    out
}

/// Format MS-DOS date/time fields into `YYYY-MM-DD HH:MM`.
pub fn format_dos_datetime(dos_time: u16, dos_date: u16) -> String {
    if dos_date == 0 {
        return String::new();
    }
    let year = ((dos_date >> 9) & 0x7F) as u32 + 1980;
    let month = (dos_date >> 5) & 0x0F;
    let day = dos_date & 0x1F;
    let hour = (dos_time >> 11) & 0x1F;
    let minute = (dos_time >> 5) & 0x3F;
    if month == 0 || month > 12 || day == 0 || day > 31 {
        return String::new();
    }
    format!("{year:04}-{month:02}-{day:02} {hour:02}:{minute:02}")
}

/// Format Unix epoch seconds (UTC) into `YYYY-MM-DD HH:MM` using Howard Hinnant's civil calendar algorithm.
pub fn format_unix_epoch_utc(epoch_sec: u64) -> String {
    if epoch_sec == 0 {
        return String::new();
    }
    // Clamp absurd dates beyond year 9999 to keep formatting clean and safe.
    if epoch_sec > 253_402_300_799 {
        return String::new();
    }
    let days = (epoch_sec / 86_400) as i64;
    let rem = epoch_sec % 86_400;
    let hour = rem / 3_600;
    let minute = (rem % 3_600) / 60;

    let z = days + 719_468;
    let era = if z >= 0 { z } else { z - 146_096 } / 146_097;
    let doe = (z - era * 146_097) as u64;
    let yoe = (doe - doe / 1_460 + doe / 36_524 - doe / 146_096) / 365;
    let mut y = yoe as i64 + era * 400;
    let doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    let mp = (5 * doy + 2) / 153;
    let d = doy - (153 * mp + 2) / 5 + 1;
    let m = if mp < 10 { mp + 3 } else { mp - 9 };
    if m <= 2 {
        y += 1;
    }
    format!("{y:04}-{m:02}-{d:02} {hour:02}:{minute:02}")
}

/// Normalize archive entry paths (`\` -> `/`, strip leading `./` and `/`).
pub fn normalize_archive_path(raw: &str) -> String {
    let mut s = raw.replace('\\', "/");
    while let Some(rest) = s.strip_prefix("./") {
        s = rest.to_string();
    }
    while let Some(rest) = s.strip_prefix('/') {
        s = rest.to_string();
    }
    s
}

/// Normalize archive entry path and ASCII-lowercase it.
pub fn normalize_archive_path_lower(raw: &str) -> String {
    normalize_archive_path(raw).to_ascii_lowercase()
}

/// Replace any invalid UTF-8 bytes with U+FFFD without panicking.
pub fn bytes_to_utf8_lossy(data: &[u8]) -> String {
    String::from_utf8_lossy(data).into_owned()
}

/// Build valid PNG bytes (RGBA8, Sub filter) using pure-Rust DEFLATE (`miniz_oxide`) and CRC-32.
pub fn encode_rgba_to_png_bytes(rgba: &[u8], width: u32, height: u32) -> Option<Vec<u8>> {
    if width == 0 || height == 0 || width > 8192 || height > 8192 {
        return None;
    }
    let row_stride = (width as usize).checked_mul(4)?;
    let expected = row_stride.checked_mul(height as usize)?;
    if rgba.len() < expected {
        return None;
    }
    let filtered_len = row_stride.checked_add(1)?.checked_mul(height as usize)?;
    let mut filtered = Vec::with_capacity(filtered_len);
    for y in 0..height as usize {
        let src = &rgba[y * row_stride..(y + 1) * row_stride];
        filtered.push(1); // Sub filter
        for i in 0..row_stride {
            if i < 4 {
                filtered.push(src[i]);
            } else {
                filtered.push(src[i].wrapping_sub(src[i - 4]));
            }
        }
    }

    let compressed = crate::inflate::deflate_zlib_fast(&filtered);

    const PNG_SIG: [u8; 8] = [0x89, b'P', b'N', b'G', 0x0D, 0x0A, 0x1A, 0x0A];
    let mut out = Vec::with_capacity(64 + compressed.len());
    out.extend_from_slice(&PNG_SIG);

    let mut ihdr = [0u8; 13];
    ihdr[0..4].copy_from_slice(&width.to_be_bytes());
    ihdr[4..8].copy_from_slice(&height.to_be_bytes());
    ihdr[8] = 8; // bit depth
    ihdr[9] = 6; // RGBA
    append_png_chunk(&mut out, *b"IHDR", &ihdr);
    append_png_chunk(&mut out, *b"IDAT", &compressed);
    append_png_chunk(&mut out, *b"IEND", &[]);
    Some(out)
}

fn append_png_chunk(out: &mut Vec<u8>, chunk_type: [u8; 4], payload: &[u8]) {
    out.extend_from_slice(&(payload.len() as u32).to_be_bytes());
    out.extend_from_slice(&chunk_type);
    out.extend_from_slice(payload);
    let mut crc = crc32_update(0, &chunk_type);
    crc = crc32_update(crc, payload);
    out.extend_from_slice(&crc.to_be_bytes());
}

/// Strip leading UTF-8 BOM if present.
#[inline]
pub fn strip_utf8_bom(data: &[u8]) -> &[u8] {
    data.strip_prefix(&[0xEF, 0xBB, 0xBF]).unwrap_or(data)
}

/// Fast ASCII-case-insensitive prefix check.
#[inline]
pub fn starts_with_ignore_ascii_case(s: &[u8], prefix: &[u8]) -> bool {
    s.len() >= prefix.len() && s[..prefix.len()].eq_ignore_ascii_case(prefix)
}

/// Convert UTF-8 string to UTF-16 code units.
#[inline]
pub fn utf8_to_utf16(s: &str) -> Vec<u16> {
    s.encode_utf16().collect()
}
