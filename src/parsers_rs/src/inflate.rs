#![forbid(unsafe_code)]

//! Pure-Rust bounded DEFLATE / zlib / gzip inflate & deflate built on `miniz_oxide`.
//! Replaces raw C `zlib` across all FuyuKit P0 untrusted-file parsers.

use miniz_oxide::deflate::compress_to_vec_zlib;
use miniz_oxide::inflate::core::{decompress, inflate_flags, DecompressorOxide};
use miniz_oxide::inflate::TINFLStatus;

/// Result of bounded inflation: `output`, `consumed` input bytes, and whether output hit `max_out`.
pub struct InflateResult {
    pub data: Vec<u8>,
    pub consumed: usize,
    pub truncated: bool,
}

fn inflate_core_bounded(input: &[u8], max_out: usize, zlib_wrapper: bool) -> Option<InflateResult> {
    if input.is_empty() || max_out == 0 {
        return None;
    }

    let mut flags = inflate_flags::TINFL_FLAG_USING_NON_WRAPPING_OUTPUT_BUF;
    if zlib_wrapper {
        flags |= inflate_flags::TINFL_FLAG_PARSE_ZLIB_HEADER;
    }

    let mut decomp = DecompressorOxide::new();
    let cap = max_out.min(64 * 1024);
    let mut out = vec![0u8; cap];
    let mut in_pos = 0usize;
    let mut out_pos = 0usize;

    loop {
        if out_pos == out.len() {
            if out.len() >= max_out {
                return Some(InflateResult {
                    data: out,
                    consumed: in_pos,
                    truncated: true,
                });
            }
            let next_len = out.len().saturating_mul(2).min(max_out);
            if next_len <= out.len() {
                break;
            }
            out.resize(next_len, 0);
        }

        let (status, consumed, produced) = decompress(&mut decomp, &input[in_pos..], &mut out, out_pos, flags);
        in_pos = in_pos.saturating_add(consumed);
        out_pos = out_pos.saturating_add(produced);

        match status {
            TINFLStatus::Done => {
                out.truncate(out_pos);
                return Some(InflateResult {
                    data: out,
                    consumed: in_pos,
                    truncated: false,
                });
            }
            TINFLStatus::HasMoreOutput => {
                if out_pos >= max_out {
                    out.truncate(max_out);
                    return Some(InflateResult {
                        data: out,
                        consumed: in_pos,
                        truncated: true,
                    });
                }
            }
            TINFLStatus::NeedsMoreInput => {
                // Truncated/streaming input: keep partial output if non-empty.
                if out_pos > 0 {
                    out.truncate(out_pos);
                    return Some(InflateResult {
                        data: out,
                        consumed: in_pos,
                        truncated: true,
                    });
                }
                return None;
            }
            _ => {
                // Corrupt stream: if partial output was already produced, caller may still inspect it;
                // otherwise report clean failure without panicking.
                if out_pos > 0 {
                    out.truncate(out_pos);
                    return Some(InflateResult {
                        data: out,
                        consumed: in_pos,
                        truncated: true,
                    });
                }
                return None;
            }
        }
    }

    if out_pos == 0 {
        None
    } else {
        out.truncate(out_pos);
        Some(InflateResult {
            data: out,
            consumed: in_pos,
            truncated: out_pos >= max_out,
        })
    }
}

/// Inflate a raw RFC 1951 DEFLATE stream (ZIP method 8) with a hard output cap.
pub fn inflate_raw_bounded(input: &[u8], max_out: usize) -> Option<InflateResult> {
    inflate_core_bounded(input, max_out, false)
}

/// Inflate a zlib-wrapped stream (RFC 1950: PDF FlateDecode, WOFF1, PNG) with a hard output cap.
pub fn inflate_zlib_bounded(input: &[u8], max_out: usize) -> Option<InflateResult> {
    inflate_core_bounded(input, max_out, true)
}

/// Compress bytes into a fast zlib stream (level 1, matches `Z_BEST_SPEED`).
pub fn deflate_zlib_fast(input: &[u8]) -> Vec<u8> {
    compress_to_vec_zlib(input, 1)
}

/// Parsed RFC 1952 gzip member metadata and payload start offset.
pub struct GzipHeader {
    pub payload_offset: usize,
    pub original_name: Option<String>,
    pub mtime: u32,
}

/// Safely parse an RFC 1952 gzip header without panicking on truncated/malformed headers.
pub fn parse_gzip_header(data: &[u8]) -> Option<GzipHeader> {
    if data.len() < 10 || data[0] != 0x1F || data[1] != 0x8B || data[2] != 8 {
        return None;
    }
    let flags = data[3];
    let mtime = u32::from_le_bytes([data[4], data[5], data[6], data[7]]);
    let mut pos = 10usize;

    // FEXTRA
    if (flags & 0x04) != 0 {
        let xlen_bytes = data.get(pos..pos.checked_add(2)?)?;
        let xlen = u16::from_le_bytes([xlen_bytes[0], xlen_bytes[1]]) as usize;
        pos = pos.checked_add(2)?.checked_add(xlen)?;
        if pos > data.len() {
            return None;
        }
    }

    // FNAME
    let mut original_name = None;
    if (flags & 0x08) != 0 {
        let start = pos;
        let nul = data.get(start..)?.iter().position(|&b| b == 0)?;
        let name_bytes = data.get(start..start + nul)?;
        if !name_bytes.is_empty() {
            original_name = Some(String::from_utf8_lossy(name_bytes).into_owned());
        }
        pos = start.checked_add(nul)?.checked_add(1)?;
    }

    // FCOMMENT
    if (flags & 0x10) != 0 {
        let start = pos;
        let nul = data.get(start..)?.iter().position(|&b| b == 0)?;
        pos = start.checked_add(nul)?.checked_add(1)?;
    }

    // FHCRC
    if (flags & 0x02) != 0 {
        pos = pos.checked_add(2)?;
        if pos > data.len() {
            return None;
        }
    }

    Some(GzipHeader {
        payload_offset: pos,
        original_name,
        mtime,
    })
}

/// Inflate a single-member gzip buffer (RFC 1952) with a hard output cap.
pub fn inflate_gzip_bounded(input: &[u8], max_out: usize) -> Option<(GzipHeader, InflateResult)> {
    let header = parse_gzip_header(input)?;
    let body = input.get(header.payload_offset..)?;
    let res = inflate_raw_bounded(body, max_out)?;
    Some((header, res))
}

/// Streaming gzip member reader for `.tar.gz` inspection: inflates on demand up to `max_out`.
pub struct StreamingGzipReader<'a> {
    input: &'a [u8],
    in_pos: usize,
    decomp: DecompressorOxide,
    ring: Vec<u8>,
    ring_pos: usize,
    ring_len: usize,
    total_out: usize,
    max_out: usize,
    eof: bool,
    pub truncated: bool,
}

impl<'a> StreamingGzipReader<'a> {
    pub fn new(gzip_bytes: &'a [u8], max_out: usize) -> Option<Self> {
        let header = parse_gzip_header(gzip_bytes)?;
        Some(Self {
            input: gzip_bytes,
            in_pos: header.payload_offset,
            decomp: DecompressorOxide::new(),
            ring: vec![0u8; 64 * 1024],
            ring_pos: 0,
            ring_len: 0,
            total_out: 0,
            max_out,
            eof: false,
            truncated: false,
        })
    }

    /// Read up to `dst.len()` decompressed bytes.
    pub fn read(&mut self, dst: &mut [u8]) -> usize {
        let mut produced = 0usize;
        while produced < dst.len() {
            if self.ring_pos < self.ring_len {
                let avail = self.ring_len - self.ring_pos;
                let take = avail.min(dst.len() - produced);
                dst[produced..produced + take]
                    .copy_from_slice(&self.ring[self.ring_pos..self.ring_pos + take]);
                self.ring_pos += take;
                produced += take;
                continue;
            }
            if self.eof {
                break;
            }
            if self.total_out >= self.max_out {
                self.truncated = true;
                self.eof = true;
                break;
            }
            let allow = self.ring.len().min(self.max_out - self.total_out);
            let (status, consumed, out_n) = decompress(
                &mut self.decomp,
                &self.input[self.in_pos..],
                &mut self.ring[..allow],
                0,
                inflate_flags::TINFL_FLAG_USING_NON_WRAPPING_OUTPUT_BUF,
            );
            self.in_pos = self.in_pos.saturating_add(consumed);
            self.total_out = self.total_out.saturating_add(out_n);
            self.ring_pos = 0;
            self.ring_len = out_n;
            match status {
                TINFLStatus::Done => {
                    self.eof = true;
                }
                TINFLStatus::HasMoreOutput => {}
                _ => {
                    self.eof = true;
                }
            }
            if out_n == 0 && consumed == 0 {
                self.eof = true;
            }
        }
        produced
    }

    /// Skip `count` decompressed bytes.
    pub fn skip(&mut self, mut count: u64) -> bool {
        let mut scratch = [0u8; 4096];
        while count > 0 {
            let step = (count as usize).min(scratch.len());
            let got = self.read(&mut scratch[..step]);
            if got < step {
                return false;
            }
            count -= got as u64;
        }
        true
    }
}
