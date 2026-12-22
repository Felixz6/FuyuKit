#![forbid(unsafe_code)]

//! Unified memory-safe ZIP + ZIP64 reader shared by:
//! - `ArchivePreview` (tail + Central Directory split inspection for multi-GB files)
//! - `ZipXmlExtractor` (in-memory CD + local-header streaming fallback)
//! - `OfficeAndPdfPreview` (in-memory OOXML extraction)
//! - `DesignAndCadPreview` (in-memory ZIP CDR preview extraction)

use crate::inflate::inflate_raw_bounded;
use crate::json::JsonBuf;
use crate::reader::{
    format_dos_datetime, normalize_archive_path, normalize_archive_path_lower, read_le_u16,
    read_le_u32, read_le_u64,
};

pub const ZIP_EOCD_SIG: u32 = 0x0605_4B50;
pub const ZIP64_LOCATOR_SIG: u32 = 0x0706_4B50;
pub const ZIP64_EOCD_SIG: u32 = 0x0606_4B50;
pub const ZIP_CD_SIG: u32 = 0x0201_4B50;
pub const ZIP_LOCAL_SIG: u32 = 0x0403_4B50;

pub const MAX_CENTRAL_DIR_BYTES: usize = 16 * 1024 * 1024;

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct EocdInfo {
    pub total_entries: u64,
    pub cd_size: u64,
    pub cd_offset: u64,
    pub has_zip64_locator: bool,
    pub zip64_eocd_offset: u64,
}

#[derive(Debug, Clone)]
pub struct ZipEntry {
    pub name_raw: Vec<u8>,
    pub name: String,
    pub lower_name: String,
    pub utf8_flag: bool,
    pub valid_utf8: bool,
    pub is_dir: bool,
    pub encrypted: bool,
    pub method: u16,
    pub compressed_size: u64,
    pub uncompressed_size: u64,
    pub local_header_offset: u64,
    pub dos_time: u16,
    pub dos_date: u16,
}

/// Locate the EOCD record (and optional ZIP64 locator) inside a tail slice ending at `file_size`.
pub fn find_eocd_in_tail(tail: &[u8], file_size: u64) -> Option<EocdInfo> {
    if tail.len() < 22 || file_size < 22 {
        return None;
    }
    let tail_start = file_size.checked_sub(tail.len() as u64)?;
    let max_idx = tail.len() - 22;
    for idx in (0..=max_idx).rev() {
        if read_le_u32(tail, idx)? != ZIP_EOCD_SIG {
            continue;
        }
        let comment_len = read_le_u16(tail, idx + 20)? as usize;
        if idx.checked_add(22)?.checked_add(comment_len)? > tail.len() {
            continue;
        }
        let abs_pos = tail_start.checked_add(idx as u64)?;
        let mut total_entries = read_le_u16(tail, idx + 10)? as u64;
        let mut cd_size = read_le_u32(tail, idx + 12)? as u64;
        let mut cd_offset = read_le_u32(tail, idx + 16)? as u64;
        let mut has_zip64_locator = false;
        let mut zip64_eocd_offset = 0u64;

        if idx >= 20 && read_le_u32(tail, idx - 20)? == ZIP64_LOCATOR_SIG {
            has_zip64_locator = true;
            zip64_eocd_offset = read_le_u64(tail, idx - 12)?;
            // If ZIP64 EOCD itself is inside this tail slice, resolve immediately.
            if zip64_eocd_offset >= tail_start {
                if let Some(rel) = (zip64_eocd_offset - tail_start).try_into().ok() {
                    if let Some((ze, zsz, zoff)) = parse_zip64_eocd(tail.get(rel..).unwrap_or(&[]))
                    {
                        total_entries = ze;
                        cd_size = zsz;
                        cd_offset = zoff;
                        has_zip64_locator = false;
                    }
                }
            }
        }

        // Reject bogus EOCD candidates whose CD cannot fit before EOCD when no unresolved ZIP64 locator exists.
        if !has_zip64_locator && cd_size > 0 {
            let cd_end = cd_offset.saturating_add(cd_size);
            if cd_offset >= file_size || cd_end > abs_pos.saturating_add(22) {
                continue;
            }
        }

        return Some(EocdInfo {
            total_entries,
            cd_size,
            cd_offset,
            has_zip64_locator,
            zip64_eocd_offset,
        });
    }
    None
}

/// Parse a 56-byte ZIP64 End of Central Directory record -> `(total_entries, cd_size, cd_offset)`.
pub fn parse_zip64_eocd(z64: &[u8]) -> Option<(u64, u64, u64)> {
    if z64.len() < 56 || read_le_u32(z64, 0)? != ZIP64_EOCD_SIG {
        return None;
    }
    Some((
        read_le_u64(z64, 32)?,
        read_le_u64(z64, 40)?,
        read_le_u64(z64, 48)?,
    ))
}

/// Parse Central Directory bytes into validated `ZipEntry` records with ZIP64 extra-field handling.
pub fn parse_central_directory(cd: &[u8], max_entries: usize) -> (Vec<ZipEntry>, bool) {
    let mut entries = Vec::new();
    let mut truncated = false;
    let mut pos = 0usize;

    while let Some(sig) = read_le_u32(cd, pos) {
        if sig != ZIP_CD_SIG {
            break;
        }
        let Some(flags) = read_le_u16(cd, pos + 8) else {
            truncated = true;
            break;
        };
        let Some(method) = read_le_u16(cd, pos + 10) else {
            truncated = true;
            break;
        };
        let Some(dos_time) = read_le_u16(cd, pos + 12) else {
            truncated = true;
            break;
        };
        let Some(dos_date) = read_le_u16(cd, pos + 14) else {
            truncated = true;
            break;
        };
        let mut comp_size = read_le_u32(cd, pos + 20).unwrap_or(0) as u64;
        let mut uncomp_size = read_le_u32(cd, pos + 24).unwrap_or(0) as u64;
        let name_len = read_le_u16(cd, pos + 28).unwrap_or(0) as usize;
        let extra_len = read_le_u16(cd, pos + 30).unwrap_or(0) as usize;
        let comment_len = read_le_u16(cd, pos + 32).unwrap_or(0) as usize;
        let ext_attr = read_le_u32(cd, pos + 38).unwrap_or(0);
        let mut local_off = read_le_u32(cd, pos + 42).unwrap_or(0) as u64;

        let Some(entry_end) = pos
            .checked_add(46)
            .and_then(|v| v.checked_add(name_len))
            .and_then(|v| v.checked_add(extra_len))
            .and_then(|v| v.checked_add(comment_len))
        else {
            truncated = true;
            break;
        };
        if entry_end > cd.len() {
            truncated = true;
            break;
        }

        let name_start = pos + 46;
        let extra_start = name_start + name_len;
        let extra_end = extra_start + extra_len;

        // Parse ZIP64 Extended Information Extra Field (0x0001) when any 32-bit field is 0xFFFFFFFF.
        if (uncomp_size == 0xFFFF_FFFF || comp_size == 0xFFFF_FFFF || local_off == 0xFFFF_FFFF)
            && extra_len >= 4
        {
            let mut epos = extra_start;
            while let Some(hid) = read_le_u16(cd, epos) {
                let Some(hsz) = read_le_u16(cd, epos + 2) else {
                    break;
                };
                epos = epos.saturating_add(4);
                let field_end = match epos.checked_add(hsz as usize) {
                    Some(v) if v <= extra_end => v,
                    _ => break,
                };
                if hid == 0x0001 {
                    let mut fpos = epos;
                    if uncomp_size == 0xFFFF_FFFF && fpos + 8 <= field_end {
                        if let Some(v) = read_le_u64(cd, fpos) {
                            uncomp_size = v;
                            fpos += 8;
                        }
                    }
                    if comp_size == 0xFFFF_FFFF && fpos + 8 <= field_end {
                        if let Some(v) = read_le_u64(cd, fpos) {
                            comp_size = v;
                            fpos += 8;
                        }
                    }
                    if local_off == 0xFFFF_FFFF && fpos + 8 <= field_end {
                        if let Some(v) = read_le_u64(cd, fpos) {
                            local_off = v;
                        }
                    }
                    break;
                }
                epos = field_end;
            }
        }

        let name_raw = cd[name_start..extra_start].to_vec();
        let utf8_flag = (flags & 0x0800) != 0;
        let valid_utf8 = std::str::from_utf8(&name_raw).is_ok();
        let decoded = String::from_utf8_lossy(&name_raw);
        let mut normalized = normalize_archive_path(&decoded);
        let is_dir = normalized.ends_with('/') || (ext_attr & 0x10) != 0;
        while normalized.ends_with('/') {
            normalized.pop();
        }
        let lower_name = normalized.to_ascii_lowercase();
        let encrypted = (flags & 0x0001) != 0;

        if !normalized.is_empty() {
            if entries.len() < max_entries {
                entries.push(ZipEntry {
                    name_raw,
                    name: normalized,
                    lower_name,
                    utf8_flag,
                    valid_utf8,
                    is_dir,
                    encrypted,
                    method,
                    compressed_size: comp_size,
                    uncompressed_size: uncomp_size,
                    local_header_offset: local_off,
                    dos_time,
                    dos_date,
                });
            } else {
                truncated = true;
            }
        }

        pos = entry_end;
    }

    (entries, truncated)
}

/// Inspect a ZIP Central Directory buffer and serialize an `ArchivePreviewResult` JSON payload.
/// Entries whose raw bytes are not valid UTF-8 include `rawNameHex` so the Windows caller can decode via ACP/GBK.
pub fn inspect_zip_cd_to_json(
    cd: &[u8],
    total_entries_hint: u64,
    cd_was_truncated: bool,
    max_display_entries: usize,
) -> String {
    let mut parsed_count = 0u64;
    let mut total_files = 0u64;
    let mut total_folders = 0u64;
    let mut total_uncomp = 0u64;
    let mut any_encrypted = false;
    let mut truncated = cd_was_truncated;
    let mut display: Vec<ZipEntry> = Vec::new();

    // Parse full CD without losing accurate file/folder/byte totals while capping stored entries.
    let (all_entries, parse_trunc) = parse_central_directory(cd, 200_000);
    if parse_trunc {
        truncated = true;
    }
    for entry in all_entries {
        parsed_count = parsed_count.saturating_add(1);
        if entry.encrypted {
            any_encrypted = true;
        }
        if entry.is_dir {
            total_folders = total_folders.saturating_add(1);
        } else {
            total_files = total_files.saturating_add(1);
            total_uncomp = total_uncomp.saturating_add(entry.uncompressed_size);
        }
        if display.len() < max_display_entries {
            display.push(entry);
        } else {
            truncated = true;
        }
    }

    let total_entries = parsed_count.max(total_entries_hint);
    serialize_archive_json(
        true,
        "",
        "",
        any_encrypted,
        truncated,
        total_entries,
        total_files,
        total_folders,
        total_uncomp,
        &display,
    )
}

#[allow(clippy::too_many_arguments)]
pub fn serialize_archive_json(
    ok: bool,
    format: &str,
    detail_note: &str,
    encrypted: bool,
    truncated: bool,
    total_entries: u64,
    total_files: u64,
    total_folders: u64,
    total_uncompressed_bytes: u64,
    entries: &[ZipEntry],
) -> String {
    let mut j = JsonBuf::with_capacity(256 + entries.len() * 120);
    j.raw("{\"ok\":");
    j.push_bool(ok);
    if !format.is_empty() {
        j.raw(",\"format\":");
        j.push_str_escaped(format);
    }
    if !detail_note.is_empty() {
        j.raw(",\"detailNote\":");
        j.push_str_escaped(detail_note);
    }
    j.raw(",\"encrypted\":");
    j.push_bool(encrypted);
    j.raw(",\"truncated\":");
    j.push_bool(truncated);
    j.raw(",\"totalEntries\":");
    j.push_u64(total_entries);
    j.raw(",\"totalFiles\":");
    j.push_u64(total_files);
    j.raw(",\"totalFolders\":");
    j.push_u64(total_folders);
    j.raw(",\"totalUncompressedBytes\":");
    j.push_u64(total_uncompressed_bytes);
    j.raw(",\"entries\":[");
    for (idx, e) in entries.iter().enumerate() {
        if idx > 0 {
            j.raw(",");
        }
        j.raw("{\"path\":");
        j.push_str_escaped(&e.name);
        if !e.utf8_flag && !e.valid_utf8 {
            j.raw(",\"rawNameHex\":\"");
            for &b in &e.name_raw {
                const HEX: &[u8; 16] = b"0123456789abcdef";
                let s = [HEX[(b >> 4) as usize] as char, HEX[(b & 0x0F) as usize] as char];
                let mut buf = [0u8; 2];
                let a = s[0].encode_utf8(&mut buf);
                j.raw(a);
                let mut buf2 = [0u8; 2];
                let b_str = s[1].encode_utf8(&mut buf2);
                j.raw(b_str);
            }
            j.raw("\"");
        }
        j.raw(",\"isDirectory\":");
        j.push_bool(e.is_dir);
        j.raw(",\"uncompressedSize\":");
        j.push_u64(if e.is_dir { 0 } else { e.uncompressed_size });
        j.raw(",\"compressedSize\":");
        j.push_u64(if e.is_dir { 0 } else { e.compressed_size });
        j.raw(",\"encrypted\":");
        j.push_bool(e.encrypted);
        let modified = format_dos_datetime(e.dos_time, e.dos_date);
        j.raw(",\"modified\":");
        j.push_str_escaped(&modified);
        j.raw("}");
    }
    j.raw("]}");
    j.into_string()
}

/// Safe in-memory ZIP / ZIP64 archive reader with strict decompression-bomb caps.
pub struct MemoryZip<'a> {
    data: &'a [u8],
    pub entries: Vec<ZipEntry>,
}

impl<'a> MemoryZip<'a> {
    pub fn open(data: &'a [u8], max_entries: usize) -> Option<Self> {
        if data.len() < 22 {
            return None;
        }
        let tail_len = data.len().min(65_557 + 64);
        let tail = &data[data.len() - tail_len..];
        let mut eocd = find_eocd_in_tail(tail, data.len() as u64)?;
        if eocd.has_zip64_locator {
            let zoff = usize::try_from(eocd.zip64_eocd_offset).ok()?;
            let zslice = data.get(zoff..)?;
            let (ze, zsz, zcd_off) = parse_zip64_eocd(zslice)?;
            eocd.total_entries = ze;
            eocd.cd_size = zsz;
            eocd.cd_offset = zcd_off;
        }
        if eocd.cd_size == 0 {
            return Some(Self {
                data,
                entries: Vec::new(),
            });
        }
        let cd_off = usize::try_from(eocd.cd_offset).ok()?;
        let cd_size = usize::try_from(eocd.cd_size).ok()?.min(MAX_CENTRAL_DIR_BYTES);
        let cd_end = cd_off.checked_add(cd_size)?;
        let cd_slice = data.get(cd_off..cd_end)?;
        let (entries, _) = parse_central_directory(cd_slice, max_entries);
        Some(Self { data, entries })
    }

    pub fn has_entry(&self, target_path: &str) -> bool {
        let lower = normalize_archive_path_lower(target_path);
        self.entries.iter().any(|e| e.lower_name == lower)
    }

    pub fn find_entry(&self, target_path: &str) -> Option<&ZipEntry> {
        let lower = normalize_archive_path_lower(target_path);
        self.entries.iter().find(|e| e.lower_name == lower)
    }

    pub fn extract_entry_bounded(&self, entry: &ZipEntry, max_out: usize) -> Option<Vec<u8>> {
        if max_out == 0 || entry.encrypted {
            return None;
        }
        let lfh_off = usize::try_from(entry.local_header_offset).ok()?;
        if read_le_u32(self.data, lfh_off)? != ZIP_LOCAL_SIG {
            return None;
        }
        let name_len = read_le_u16(self.data, lfh_off + 26)? as usize;
        let extra_len = read_le_u16(self.data, lfh_off + 28)? as usize;
        let data_off = lfh_off
            .checked_add(30)?
            .checked_add(name_len)?
            .checked_add(extra_len)?;
        let comp_size = usize::try_from(entry.compressed_size).ok()?;
        let data_end = data_off.checked_add(comp_size)?;
        let comp = self.data.get(data_off..data_end)?;

        match entry.method {
            0 => {
                let take = comp.len().min(max_out);
                Some(comp[..take].to_vec())
            }
            8 => {
                let cap = if entry.uncompressed_size > 0 {
                    usize::try_from(entry.uncompressed_size)
                        .unwrap_or(max_out)
                        .min(max_out)
                } else {
                    max_out
                };
                inflate_raw_bounded(comp, cap.max(1)).map(|r| r.data)
            }
            _ => None,
        }
    }

    pub fn extract_by_name_bounded(&self, target_path: &str, max_out: usize) -> Option<Vec<u8>> {
        let entry = self.find_entry(target_path)?;
        self.extract_entry_bounded(entry, max_out)
    }

    pub fn extract_text_bounded(&self, target_path: &str, max_out: usize) -> Option<String> {
        let bytes = self.extract_by_name_bounded(target_path, max_out)?;
        Some(String::from_utf8_lossy(&bytes).into_owned())
    }
}

/// Fallback sequential local-header scan for truncated or non-standard ZIPs without a valid EOCD.
pub fn scan_local_headers_entries<F>(
    data: &[u8],
    max_total_uncompressed: usize,
    mut on_entry: F,
) where
    F: FnMut(&str, Vec<u8>) -> bool,
{
    let mut offset = 0usize;
    let mut total_uncomp = 0usize;
    while let Some(sig) = read_le_u32(data, offset) {
        if sig != ZIP_LOCAL_SIG || total_uncomp >= max_total_uncompressed {
            break;
        }
        let Some(flags) = read_le_u16(data, offset + 6) else {
            break;
        };
        let Some(method) = read_le_u16(data, offset + 8) else {
            break;
        };
        let Some(comp_size) = read_le_u32(data, offset + 18) else {
            break;
        };
        let Some(uncomp_size) = read_le_u32(data, offset + 22) else {
            break;
        };
        let Some(name_len) = read_le_u16(data, offset + 26) else {
            break;
        };
        let Some(extra_len) = read_le_u16(data, offset + 28) else {
            break;
        };
        let Some(name_start) = offset.checked_add(30) else {
            break;
        };
        let Some(name_end) = name_start.checked_add(name_len as usize) else {
            break;
        };
        let Some(data_off) = name_end.checked_add(extra_len as usize) else {
            break;
        };
        if data_off > data.len() {
            break;
        }

        let name_raw = &data[name_start..name_end];
        let lower_name = normalize_archive_path_lower(&String::from_utf8_lossy(name_raw));
        let has_dd = (flags & 0x08) != 0 && comp_size == 0;
        let remain = max_total_uncompressed - total_uncomp;
        let mut consumed = 0usize;

        let extracted = if !has_dd {
            let Some(end) = data_off.checked_add(comp_size as usize) else {
                break;
            };
            if end > data.len() {
                break;
            }
            let comp = &data[data_off..end];
            consumed = comp_size as usize;
            match method {
                0 => Some(comp[..comp.len().min(remain)].to_vec()),
                8 => {
                    let cap = if uncomp_size > 0 {
                        (uncomp_size as usize).min(remain)
                    } else {
                        remain
                    };
                    inflate_raw_bounded(comp, cap.max(1)).map(|r| r.data)
                }
                _ => None,
            }
        } else if method == 8 {
            if let Some(res) = inflate_raw_bounded(&data[data_off..], remain) {
                consumed = res.consumed;
                Some(res.data)
            } else {
                None
            }
        } else {
            None
        };

        if let Some(payload) = extracted {
            if !payload.is_empty() {
                total_uncomp = total_uncomp.saturating_add(payload.len());
                if !on_entry(&lower_name, payload) {
                    break;
                }
            }
        }

        if has_dd {
            let search_from = data_off.saturating_add(consumed);
            match crate::reader::find_bytes(data, &ZIP_LOCAL_SIG.to_le_bytes(), search_from) {
                Some(next) if next > offset => offset = next,
                _ => break,
            }
        } else {
            offset = data_off.saturating_add(comp_size as usize);
        }
    }
}
