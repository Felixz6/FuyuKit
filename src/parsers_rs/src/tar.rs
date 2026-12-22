#![forbid(unsafe_code)]

//! Safe TAR (USTAR / GNU LongLink / PAX / base-256) and GZ / TAR.GZ archive inspector.

use crate::inflate::{parse_gzip_header, StreamingGzipReader};
use crate::json::JsonBuf;
use crate::reader::{format_unix_epoch_utc, normalize_archive_path};

pub const MAX_GZIP_SCAN_BYTES: usize = 64 * 1024 * 1024;

fn parse_tar_octal(field: &[u8]) -> u64 {
    if let Some(&first) = field.first() {
        if (first & 0x80) != 0 {
            let mut val = 0u64;
            for &b in &field[1..] {
                val = (val << 8) | (b as u64);
            }
            return val;
        }
    }
    let mut val = 0u64;
    for &b in field {
        if b == 0 || b == b' ' {
            if val != 0 {
                break;
            }
            continue;
        }
        if b.is_ascii_digit() && b <= b'7' {
            val = val.saturating_mul(8).saturating_add((b - b'0') as u64);
        }
    }
    val
}

fn read_fixed_cstr(field: &[u8]) -> String {
    let end = field.iter().position(|&b| b == 0).unwrap_or(field.len());
    String::from_utf8_lossy(&field[..end]).into_owned()
}

fn inspect_tar_stream<R, S>(
    format_label: &str,
    max_display_entries: usize,
    mut read_fn: R,
    mut skip_fn: S,
) -> Option<String>
where
    R: FnMut(&mut [u8]) -> usize,
    S: FnMut(u64) -> bool,
{
    let mut header = [0u8; 512];
    let mut pending_long_name: Option<String> = None;
    let mut saw_any = false;
    let mut total_entries = 0u64;
    let mut total_files = 0u64;
    let mut total_folders = 0u64;
    let mut total_uncomp = 0u64;
    let mut truncated = false;
    let mut scanned = 0u64;

    struct TarEntry {
        path: String,
        is_dir: bool,
        size: u64,
        modified: String,
    }
    let mut entries = Vec::new();

    loop {
        let got = read_fn(&mut header);
        if got < 512 || header.iter().all(|&b| b == 0) {
            break;
        }
        saw_any = true;
        let entry_size = parse_tar_octal(&header[124..136]);
        let mtime = parse_tar_octal(&header[136..148]);
        let type_flag = header[156];

        let mut name = read_fixed_cstr(&header[0..100]);
        let prefix = read_fixed_cstr(&header[345..500]);
        if !prefix.is_empty() {
            name = format!("{prefix}/{name}");
        }

        let padded = entry_size.saturating_add(511) / 512 * 512;

        // GNU LongLink ('L')
        if type_flag == b'L' && entry_size > 0 && entry_size <= 8192 {
            let mut buf = vec![0u8; padded as usize];
            if (read_fn(&mut buf) as u64) < entry_size {
                break;
            }
            let mut slen = entry_size as usize;
            while slen > 0 && buf[slen - 1] == 0 {
                slen -= 1;
            }
            pending_long_name = Some(String::from_utf8_lossy(&buf[..slen]).into_owned());
            continue;
        }

        // PAX extended header ('x' / 'g')
        if (type_flag == b'x' || type_flag == b'g') && entry_size > 0 && entry_size <= 32_768 {
            let mut buf = vec![0u8; padded as usize];
            if (read_fn(&mut buf) as u64) < entry_size {
                break;
            }
            if type_flag == b'x' {
                let text = String::from_utf8_lossy(&buf[..entry_size as usize]);
                if let Some(pos) = text.find(" path=") {
                    let rest = &text[pos + 6..];
                    if let Some(nl) = rest.find('\n') {
                        if nl > 0 {
                            pending_long_name = Some(rest[..nl].to_string());
                        }
                    }
                }
            }
            continue;
        }

        if let Some(long_name) = pending_long_name.take() {
            name = long_name;
        }

        let mut clean = normalize_archive_path(&name);
        let is_dir = type_flag == b'5' || clean.ends_with('/');
        while clean.ends_with('/') {
            clean.pop();
        }

        if !clean.is_empty() {
            total_entries = total_entries.saturating_add(1);
            if is_dir {
                total_folders = total_folders.saturating_add(1);
            } else {
                total_files = total_files.saturating_add(1);
                total_uncomp = total_uncomp.saturating_add(entry_size);
            }
            if entries.len() < max_display_entries {
                entries.push(TarEntry {
                    path: clean,
                    is_dir,
                    size: if is_dir { 0 } else { entry_size },
                    modified: format_unix_epoch_utc(mtime),
                });
            } else {
                truncated = true;
            }
        }

        scanned = scanned.saturating_add(512).saturating_add(padded);
        if padded > 0 && !skip_fn(padded) {
            truncated = true;
            break;
        }
        if scanned > MAX_GZIP_SCAN_BYTES as u64 {
            truncated = true;
            break;
        }
    }

    if !saw_any {
        return None;
    }

    let mut j = JsonBuf::with_capacity(256 + entries.len() * 100);
    j.raw("{\"ok\":true,\"format\":");
    j.push_str_escaped(format_label);
    j.raw(",\"encrypted\":false,\"truncated\":");
    j.push_bool(truncated);
    j.raw(",\"totalEntries\":");
    j.push_u64(total_entries);
    j.raw(",\"totalFiles\":");
    j.push_u64(total_files);
    j.raw(",\"totalFolders\":");
    j.push_u64(total_folders);
    j.raw(",\"totalUncompressedBytes\":");
    j.push_u64(total_uncomp);
    j.raw(",\"entries\":[");
    for (idx, e) in entries.iter().enumerate() {
        if idx > 0 {
            j.raw(",");
        }
        j.raw("{\"path\":");
        j.push_str_escaped(&e.path);
        j.raw(",\"isDirectory\":");
        j.push_bool(e.is_dir);
        j.raw(",\"uncompressedSize\":");
        j.push_u64(e.size);
        j.raw(",\"compressedSize\":0,\"encrypted\":false,\"modified\":");
        j.push_str_escaped(&e.modified);
        j.raw("}");
    }
    j.raw("]}");
    Some(j.into_string())
}

/// Inspect an uncompressed TAR archive buffer.
pub fn inspect_tar_bytes(data: &[u8], max_display_entries: usize) -> Option<String> {
    let cursor = std::cell::Cell::new(0usize);
    inspect_tar_stream(
        "TAR",
        max_display_entries,
        |dst| {
            let cur = cursor.get();
            let avail = data.len().saturating_sub(cur);
            let take = avail.min(dst.len());
            if take > 0 {
                dst[..take].copy_from_slice(&data[cur..cur + take]);
                cursor.set(cur + take);
            }
            take
        },
        |bytes| {
            let cur = cursor.get();
            let step = usize::try_from(bytes).ok();
            match step.and_then(|s| cur.checked_add(s)) {
                Some(next) if next <= data.len() => {
                    cursor.set(next);
                    true
                }
                _ => false,
            }
        },
    )
}

/// Inspect a `.tar.gz` / `.tgz` archive buffer using pure-Rust streaming `miniz_oxide` inflation.
pub fn inspect_tar_gz_bytes(data: &[u8], max_display_entries: usize) -> Option<String> {
    let mut reader = StreamingGzipReader::new(data, MAX_GZIP_SCAN_BYTES)?;
    // Borrow reader via raw-free interior logic using a single closure struct? Use separate read/skip via RefCell.
    use std::cell::RefCell;
    let r = RefCell::new(&mut reader);
    let mut out = inspect_tar_stream(
        "TAR.GZ",
        max_display_entries,
        |dst| r.borrow_mut().read(dst),
        |bytes| r.borrow_mut().skip(bytes),
    )?;
    if reader.truncated {
        out = out.replacen("\"truncated\":false", "\"truncated\":true", 1);
    }
    Some(out)
}

/// Inspect a standalone `.gz` file header (ISIZE footer + RFC 1952 metadata) without inflating the whole file.
pub fn inspect_standalone_gz_bytes(data: &[u8], fallback_name: &str) -> Option<String> {
    let header = parse_gzip_header(data)?;
    let isize = if data.len() >= 4 {
        u32::from_le_bytes([
            data[data.len() - 4],
            data[data.len() - 3],
            data[data.len() - 2],
            data[data.len() - 1],
        ]) as u64
    } else {
        0
    };
    let name = header
        .original_name
        .filter(|s| !s.is_empty())
        .unwrap_or_else(|| fallback_name.to_string());
    let modified = format_unix_epoch_utc(header.mtime as u64);

    let mut j = JsonBuf::with_capacity(256);
    j.raw("{\"ok\":true,\"format\":\"GZ\",\"encrypted\":false,\"truncated\":false,\"totalEntries\":1,\"totalFiles\":1,\"totalFolders\":0,\"totalUncompressedBytes\":");
    j.push_u64(isize);
    j.raw(",\"entries\":[{\"path\":");
    j.push_str_escaped(&name);
    j.raw(",\"isDirectory\":false,\"uncompressedSize\":");
    j.push_u64(isize);
    j.raw(",\"compressedSize\":");
    j.push_u64(data.len() as u64);
    j.raw(",\"encrypted\":false,\"modified\":");
    j.push_str_escaped(&modified);
    j.raw("}]}");
    Some(j.into_string())
}
