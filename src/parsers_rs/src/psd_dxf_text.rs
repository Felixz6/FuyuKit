#![forbid(unsafe_code)]

//! Safe PSD/PSB text extraction (`<?xpacket` XMP + `TySh` UTF-16BE runs) and
//! DXF group-code `1` / `3` text line extraction for `FuyuKit_Service`.

use crate::reader::{find_bytes, read_be_u32, read_be_u64};

/// Extract XMP metadata and Photoshop `TySh` layer text from PSD/PSB bytes into UTF-8.
/// Stops early if `is_cancelled()` returns `true`.
pub fn extract_psd_ai_text(data: &[u8], mut is_cancelled: impl FnMut() -> bool) -> Option<String> {
    if data.len() < 12 {
        return None;
    }

    // Skip trailing multi-megabyte raw pixel Image Data when valid 8BPS header is present.
    let mut scan_end = data.len();
    if data.len() >= 30 && &data[0..4] == b"8BPS" {
        let ver = u16::from_be_bytes([data[4], data[5]]);
        let mut pos = 26usize;
        if let Some(color_len) = read_be_u32(data, pos) {
            pos = pos.saturating_add(4);
            let avail = data.len().saturating_sub(pos);
            pos = pos.saturating_add((color_len as usize).min(avail));
            if let Some(ir_len) = read_be_u32(data, pos) {
                pos = pos.saturating_add(4);
                let avail2 = data.len().saturating_sub(pos);
                pos = pos.saturating_add((ir_len as usize).min(avail2));
                if ver == 1 {
                    if let Some(lm_len) = read_be_u32(data, pos) {
                        scan_end = data
                            .len()
                            .min(pos.saturating_add(4).saturating_add(lm_len as usize));
                    }
                } else if ver == 2 {
                    if let Some(lm_len) = read_be_u64(data, pos) {
                        let clamped = lm_len.min(data.len() as u64) as usize;
                        scan_end = data.len().min(pos.saturating_add(8).saturating_add(clamped));
                    }
                }
            }
        }
    }

    let slice = &data[..scan_end];
    let mut out = String::new();

    if let Some(xmp_start) = find_bytes(slice, b"<?xpacket", 0) {
        if let Some(xmp_end) = find_bytes(slice, b"</xpacket>", xmp_start) {
            let xmp_bytes = &slice[xmp_start..xmp_end.saturating_add(10).min(slice.len())];
            let xmp_text = strip_xmp_tags(xmp_bytes);
            if !xmp_text.is_empty() {
                out.push_str(&xmp_text);
                out.push('\n');
            }
        }
    }

    let mut i = 0usize;
    let mut iter = 0usize;
    while i.saturating_add(4) < scan_end {
        iter = iter.wrapping_add(1);
        if (iter & 0x3FF) == 0 && is_cancelled() {
            return None;
        }
        let Some(pos) = find_bytes(slice, b"TySh", i) else {
            break;
        };
        let scan_limit = scan_end.min(pos.saturating_add(8192));
        let mut k = pos.saturating_add(4);
        while k.saturating_add(4) < scan_limit {
            let b0 = slice[k];
            let b1 = slice[k + 1];
            let starts_run = (b0 == 0x00 && (0x20..=0x7E).contains(&b1))
                || (0x4E..=0x9F).contains(&b0)
                || (0x34..=0x4D).contains(&b0);
            if starts_run {
                let mut units = Vec::new();
                while k.saturating_add(1) < scan_limit {
                    let hi = slice[k];
                    let lo = slice[k + 1];
                    if (hi == 0x00 && (0x20..=0x7E).contains(&lo))
                        || (0x4E..=0x9F).contains(&hi)
                        || (0x34..=0x4D).contains(&hi)
                    {
                        units.push(u16::from_be_bytes([hi, lo]));
                        k += 2;
                    } else {
                        break;
                    }
                }
                if units.len() >= 2 {
                    out.push_str(&String::from_utf16_lossy(&units));
                    out.push('\n');
                }
            } else {
                k += 1;
            }
        }
        i = pos.saturating_add(4);
    }

    (!out.is_empty()).then_some(out)
}

fn strip_xmp_tags(xmp: &[u8]) -> String {
    let mut inside_tag = false;
    let mut buf = Vec::with_capacity(xmp.len() / 2);
    for &c in xmp {
        if c == b'<' {
            inside_tag = true;
            buf.push(b' ');
        } else if c == b'>' {
            inside_tag = false;
        } else if !inside_tag {
            buf.push(c);
        }
    }
    String::from_utf8_lossy(&buf).into_owned()
}

/// Incremental DXF group-code `1` / `3` text extractor state machine.
/// Caller feeds raw line bytes (from SEH-safe mapped chunk copies) and receives text value slices.
pub struct DxfTextLineState {
    next_is_text_value: bool,
    pub line_number: u32,
}

impl DxfTextLineState {
    pub fn new() -> Self {
        Self {
            next_is_text_value: false,
            line_number: 1,
        }
    }

    /// Process one raw line (without trailing `\n`). Returns `Some(trimmed_len)` if this line is a
    /// DXF text value payload (group code 1 or 3).
    pub fn feed_line(&mut self, line: &[u8]) -> Option<usize> {
        let mut end = line.len();
        while end > 0 && matches!(line[end - 1], b'\r' | b'\n' | b' ') {
            end -= 1;
        }
        let line_no_ret = if self.next_is_text_value {
            self.next_is_text_value = false;
            Some(end)
        } else {
            let mut start = 0usize;
            while start < end && line[start] == b' ' {
                start += 1;
            }
            let trimmed = &line[start..end];
            if trimmed == b"1" || trimmed == b"3" {
                self.next_is_text_value = true;
            }
            None
        };
        self.line_number = self.line_number.saturating_add(1);
        line_no_ret
    }
}

impl Default for DxfTextLineState {
    fn default() -> Self {
        Self::new()
    }
}
