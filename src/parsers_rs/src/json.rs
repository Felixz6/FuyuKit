#![forbid(unsafe_code)]

//! Minimal zero-dependency RFC 8259 JSON serializer for FFI structured payloads.

use std::fmt::Write as _;

pub struct JsonBuf {
    out: String,
}

impl JsonBuf {
    pub fn with_capacity(cap: usize) -> Self {
        Self {
            out: String::with_capacity(cap),
        }
    }

    #[inline]
    pub fn raw(&mut self, s: &str) {
        self.out.push_str(s);
    }

    #[inline]
    pub fn push_str_escaped(&mut self, s: &str) {
        self.out.push('"');
        for ch in s.chars() {
            match ch {
                '"' => self.out.push_str("\\\""),
                '\\' => self.out.push_str("\\\\"),
                '\n' => self.out.push_str("\\n"),
                '\r' => self.out.push_str("\\r"),
                '\t' => self.out.push_str("\\t"),
                '\u{08}' => self.out.push_str("\\b"),
                '\u{0C}' => self.out.push_str("\\f"),
                c if (c as u32) < 0x20 => {
                    let _ = write!(self.out, "\\u{:04x}", c as u32);
                }
                c => self.out.push(c),
            }
        }
        self.out.push('"');
    }

    #[inline]
    pub fn push_f64(&mut self, v: f64) {
        if v.is_finite() {
            let _ = write!(self.out, "{v}");
        } else {
            self.out.push('0');
        }
    }

    #[inline]
    pub fn push_f32(&mut self, v: f32) {
        if v.is_finite() {
            let _ = write!(self.out, "{v}");
        } else {
            self.out.push('0');
        }
    }

    #[inline]
    pub fn push_bool(&mut self, v: bool) {
        self.out.push_str(if v { "true" } else { "false" });
    }

    #[inline]
    pub fn push_u64(&mut self, v: u64) {
        let _ = write!(self.out, "{v}");
    }

    #[inline]
    pub fn push_i64(&mut self, v: i64) {
        let _ = write!(self.out, "{v}");
    }

    #[inline]
    pub fn push_u32(&mut self, v: u32) {
        let _ = write!(self.out, "{v}");
    }

    #[inline]
    pub fn push_i32(&mut self, v: i32) {
        let _ = write!(self.out, "{v}");
    }

    #[inline]
    pub fn push_usize(&mut self, v: usize) {
        let _ = write!(self.out, "{v}");
    }

    pub fn into_string(self) -> String {
        self.out
    }
}
