#![forbid(unsafe_code)]
//! Pure Rust cold-path query parser helpers for `SearchExpression.cpp`.
//!
//! Handles fullwidth operator colon folding, category macro dictionaries and
//! expansion, quote/pipe/wildcard-list tokenization, locale-independent size
//! parsing, and calendar date-span/date-modifier parsing with zero external
//! dependencies and zero `unsafe`.
//!
//! Hot per-record matching (`matchWildcard`, `matchesWithDirMask`, etc.) stays
//! inline in C++ to avoid per-record FFI overhead during full-disk scans.

// ── Operator colon normalization & category macros ───────────────────────────

const KNOWN_OP_PREFIXES: &[&str] = &[
    "content:", "内容:", "文档内容:", "c:",
    "file:", "folder:", "dir:", "文件夹:",
    "ext:", "path:", "parent:", "p:",
    "regex:", "r:", "exact:", "case:", "cs:",
    "pinyin:", "py:", "nopy:", "size:",
    "dm:", "datemodified:", "date:", "modified:",
    "sort:", "orderby:",
    "doc:", "docs:", "document:", "文档:",
    "pic:", "img:", "image:", "图片:",
    "video:", "vid:", "视频:",
    "audio:", "音频:",
    "archive:", "zip:", "压缩包:",
    "code:", "代码:",
];

pub const MACRO_DOC: i32 = 0;
pub const MACRO_IMAGE: i32 = 1;
pub const MACRO_VIDEO: i32 = 2;
pub const MACRO_AUDIO: i32 = 3;
pub const MACRO_ARCHIVE: i32 = 4;
pub const MACRO_CODE: i32 = 5;

const DOC_ALIASES: &[&str] = &["doc:", "docs:", "document:", "文档:"];
const PIC_ALIASES: &[&str] = &["pic:", "img:", "image:", "图片:"];
const VIDEO_ALIASES: &[&str] = &["video:", "vid:", "视频:"];
const AUDIO_ALIASES: &[&str] = &["audio:", "音频:"];
const ARCHIVE_ALIASES: &[&str] = &["archive:", "zip:", "压缩包:"];
const CODE_ALIASES: &[&str] = &["code:", "代码:"];

const DOC_EXTS_NUL: &[u8] = b"\
doc\0docx\0docm\0dot\0dotx\0\
xls\0xlsx\0xlsm\0xlsb\0xlt\0xltx\0\
ppt\0pptx\0pptm\0pot\0potx\0\
pdf\0txt\0md\0markdown\0rtf\0csv\0tsv\0\
wps\0wpt\0et\0ett\0dps\0dpt\0\
ofd\0xps\0odt\0ods\0odp\0\
pages\0numbers\0key\0\
epub\0mobi\0azw3\0chm\0\
eml\0msg\0one\0xmind\0\
tex\0bib\0rst\0adoc\0org\0log\0diff\0patch";

const PIC_EXTS_NUL: &[u8] = b"\
jpg\0jpeg\0png\0webp\0gif\0bmp\0svg\0ico\0tif\0tiff\0\
avif\0heic\0heif\0jxl\0\
raw\0dng\0cr2\0cr3\0nef\0arw\0orf\0rw2\0raf\0\
psd\0psb\0ai\0eps\0cdr\0xcf\0sketch\0fig\0\
tga\0dds\0exr\0hdr\0cur";

const VIDEO_EXTS_NUL: &[u8] = b"\
mp4\0mkv\0avi\0mov\0wmv\0flv\0webm\0m4v\0\
mpg\0mpeg\0ts\0m2ts\0rm\0rmvb\03gp\0vob\0\
asf\0f4v\0ogv\0mts\0mp2\0divx";

const AUDIO_EXTS_NUL: &[u8] = b"\
mp3\0wav\0flac\0aac\0m4a\0ogg\0opus\0wma\0\
ape\0alac\0aiff\0aif\0amr\0mid\0midi\0wv\0\
dsf\0dff\0mka\0ac3\0m4b";

const ARCHIVE_EXTS_NUL: &[u8] = b"\
zip\0rar\07z\0tar\0gz\0tgz\0bz2\0xz\0zst\0lz4\0\
cab\0iso\0img\0dmg\0wim\0esd\0\
jar\0war\0ear\0apk\0ipa\0crx\0xpi\0deb";

const CODE_EXTS_NUL: &[u8] = b"\
cpp\0c\0h\0hpp\0hxx\0cc\0cxx\0inl\0cs\0\
rs\0go\0zig\0v\0nim\0odin\0d\0\
java\0kt\0kts\0scala\0groovy\0dart\0swift\0m\0mm\0\
ts\0tsx\0mts\0cts\0js\0jsx\0mjs\0cjs\0\
vue\0svelte\0astro\0html\0htm\0css\0scss\0sass\0less\0\
py\0pyw\0pyi\0rb\0php\0pl\0pm\0lua\0\
sh\0bash\0zsh\0ps1\0psm1\0psd1\0bat\0cmd\0vbs\0ahk\0au3\0\
sql\0prc\0fnc\0trg\0pks\0pkb\0pls\0ch\0pld\0abap\0\
asm\0s\0glsl\0hlsl\0wgsl\0\
json\0jsonc\0json5\0yaml\0yml\0toml\0xml\0xaml\0\
ini\0cfg\0conf\0proto\0graphql\0gql\0cmake\0gradle";

#[inline]
fn fast_ascii_lower_u16(ch: u16) -> u16 {
    if ch >= b'A' as u16 && ch <= b'Z' as u16 {
        ch + 32
    } else {
        ch
    }
}

#[inline]
fn is_wspace_u16(ch: u16) -> bool {
    matches!(
        ch,
        0x0009..=0x000D
            | 0x0020
            | 0x00A0
            | 0x1680
            | 0x2000..=0x200A
            | 0x2028
            | 0x2029
            | 0x202F
            | 0x205F
            | 0x3000
            | 0xFEFF
    )
}

#[inline]
fn starts_with_prefix_nocase_u16(s: &[u16], prefix: &str) -> bool {
    let mut idx = 0usize;
    for ch in prefix.encode_utf16() {
        if idx >= s.len() || fast_ascii_lower_u16(s[idx]) != fast_ascii_lower_u16(ch) {
            return false;
        }
        idx += 1;
    }
    true
}

#[inline]
fn eq_prefix_nocase_u16(s: &[u16], prefix: &str) -> bool {
    let mut idx = 0usize;
    for ch in prefix.encode_utf16() {
        if idx >= s.len() || fast_ascii_lower_u16(s[idx]) != fast_ascii_lower_u16(ch) {
            return false;
        }
        idx += 1;
    }
    idx == s.len()
}

/// Returns the index of a fullwidth colon `：` (U+FF1A) that should be folded to `:`,
/// or `None` when the token does not begin with a known search operator prefix.
pub fn find_fullwidth_operator_colon_u16(token: &[u16]) -> Option<usize> {
    let fw_pos = token.iter().position(|&c| c == 0xFF1A)?;
    if fw_pos == 0 || fw_pos > 16 {
        return None;
    }
    if let Some(ascii_pos) = token.iter().position(|&c| c == b':' as u16) {
        if ascii_pos < fw_pos {
            return None;
        }
    }
    let start = if token[0] == b'!' as u16 { 1 } else { 0 };
    let body_len = fw_pos - start;
    // Compare body (without trailing ':') against known prefix without trailing ':'.
    for &known in KNOWN_OP_PREFIXES {
        let known_no_colon = known.strip_suffix(':').unwrap_or(known);
        if known_no_colon.encode_utf16().count() == body_len
            && eq_prefix_nocase_u16(&token[start..fw_pos], known_no_colon)
        {
            return Some(fw_pos);
        }
    }
    None
}

fn normalize_fw_colon_in_place(token: &mut [u16]) {
    if let Some(pos) = find_fullwidth_operator_colon_u16(token) {
        token[pos] = b':' as u16;
    }
}

/// Matches a category macro prefix (`doc:`, `pic:`, `video:`, `audio:`, `archive:`, `code:` and aliases).
/// Returns `(macro_id, utf16_prefix_len)`.
pub fn match_category_macro_u16(token: &[u16]) -> Option<(i32, usize)> {
    const TABLE: &[(i32, &[&str])] = &[
        (MACRO_DOC, DOC_ALIASES),
        (MACRO_IMAGE, PIC_ALIASES),
        (MACRO_VIDEO, VIDEO_ALIASES),
        (MACRO_AUDIO, AUDIO_ALIASES),
        (MACRO_ARCHIVE, ARCHIVE_ALIASES),
        (MACRO_CODE, CODE_ALIASES),
    ];
    for &(id, aliases) in TABLE {
        for &alias in aliases {
            if starts_with_prefix_nocase_u16(token, alias) {
                return Some((id, alias.encode_utf16().count()));
            }
        }
    }
    None
}

/// Returns the static NUL-separated lowercase ASCII extension list for a category macro ID.
pub fn macro_extensions_nul(macro_id: i32) -> Option<&'static [u8]> {
    match macro_id {
        MACRO_DOC => Some(DOC_EXTS_NUL),
        MACRO_IMAGE => Some(PIC_EXTS_NUL),
        MACRO_VIDEO => Some(VIDEO_EXTS_NUL),
        MACRO_AUDIO => Some(AUDIO_EXTS_NUL),
        MACRO_ARCHIVE => Some(ARCHIVE_EXTS_NUL),
        MACRO_CODE => Some(CODE_EXTS_NUL),
        _ => None,
    }
}

fn strip_outer_quotes_u16(val: &mut Vec<u16>) {
    if val.len() >= 2 && val[0] == b'"' as u16 && val[val.len() - 1] == b'"' as u16 {
        val.pop();
        val.remove(0);
    } else if val.first() == Some(&(b'"' as u16)) {
        val.remove(0);
    }
}

// ── Query tokenization & macro / pipe expansion ──────────────────────────────

#[derive(Clone, Debug, PartialEq, Eq)]
pub struct TokenizedQuery {
    pub text_buf: Vec<u16>,
    pub spans: Vec<TokenSpan>,
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
#[repr(C)]
pub struct TokenSpan {
    pub offset: u32,
    pub len: u32,
    pub quoted: u8,
    pub _pad: [u8; 3],
}

#[derive(Clone)]
struct RawTok {
    text: Vec<u16>,
    quoted_literal: bool,
}

fn is_internal_pipe_prefix(s: &[u16]) -> bool {
    let body = if s.first() == Some(&(b'!' as u16)) { &s[1..] } else { s };
    starts_with_prefix_nocase_u16(body, "ext:")
        || starts_with_prefix_nocase_u16(body, "regex:")
        || starts_with_prefix_nocase_u16(body, "r:")
}

/// Tokenizes a search query with quote awareness, expands compact `|` and wildcard
/// lists (`*.a;b`), normalizes fullwidth operator colons, and splits glued category
/// macros (`doc:合同` -> `doc:` + `合同`).
pub fn tokenize_and_expand_query_u16(query: &[u16]) -> TokenizedQuery {
    let mut raw_tokens: Vec<RawTok> = Vec::new();
    let mut i = 0usize;
    let q_ch = b'"' as u16;

    while i < query.len() {
        while i < query.len() && is_wspace_u16(query[i]) {
            i += 1;
        }
        if i >= query.len() {
            break;
        }

        if query[i] == q_ch {
            i += 1;
            let start = i;
            while i < query.len() && query[i] != q_ch {
                i += 1;
            }
            let mut quoted = query[start..i].to_vec();
            if i < query.len() {
                i += 1;
            }
            if i < query.len() && !is_wspace_u16(query[i]) {
                let tail_start = i;
                let mut in_quotes = false;
                while i < query.len() && (in_quotes || !is_wspace_u16(query[i])) {
                    if query[i] == q_ch {
                        in_quotes = !in_quotes;
                    }
                    i += 1;
                }
                quoted.extend_from_slice(&query[tail_start..i]);
                raw_tokens.push(RawTok { text: quoted, quoted_literal: false });
            } else {
                raw_tokens.push(RawTok { text: quoted, quoted_literal: true });
            }
        } else {
            let start = i;
            let mut in_quotes = false;
            while i < query.len() && (in_quotes || !is_wspace_u16(query[i])) {
                if query[i] == q_ch {
                    in_quotes = !in_quotes;
                }
                i += 1;
            }
            raw_tokens.push(RawTok { text: query[start..i].to_vec(), quoted_literal: false });
        }
    }

    // Stage 2: expand compact '|' and wildcard extension lists (*.log;*.txt).
    let mut expanded: Vec<RawTok> = Vec::with_capacity(raw_tokens.len());
    let pipe = b'|' as u16;
    let semi = b';' as u16;
    let comma = b',' as u16;
    let star_dot = [b'*' as u16, b'.' as u16];

    for tok in raw_tokens {
        let is_wildcard_list = tok.text.starts_with(&star_dot)
            && (tok.text.contains(&semi) || tok.text.contains(&comma));
        if tok.quoted_literal
            || (tok.text.len() == 1 && tok.text[0] == pipe)
            || (!tok.text.contains(&pipe) && !is_wildcard_list)
            || is_internal_pipe_prefix(&tok.text)
        {
            expanded.push(tok);
            continue;
        }
        let mut seg_start = 0usize;
        let mut in_quotes = false;
        for pos in 0..tok.text.len() {
            let ch = tok.text[pos];
            if ch == q_ch {
                in_quotes = !in_quotes;
            } else if !in_quotes && (ch == pipe || (is_wildcard_list && (ch == semi || ch == comma))) {
                if pos > seg_start {
                    expanded.push(RawTok {
                        text: tok.text[seg_start..pos].to_vec(),
                        quoted_literal: false,
                    });
                }
                expanded.push(RawTok {
                    text: vec![pipe],
                    quoted_literal: false,
                });
                seg_start = pos + 1;
            }
        }
        if seg_start < tok.text.len() {
            expanded.push(RawTok {
                text: tok.text[seg_start..].to_vec(),
                quoted_literal: false,
            });
        }
    }

    // Stage 3: fold fullwidth operator colons and split glued category macros.
    let mut split_tokens: Vec<RawTok> = Vec::with_capacity(expanded.len());
    for tok in expanded {
        if !tok.quoted_literal && !tok.text.is_empty() {
            let mut norm = tok.text.clone();
            normalize_fw_colon_in_place(&mut norm);
            let has_neg = norm[0] == b'!' as u16;
            let body = if has_neg { &norm[1..] } else { &norm[..] };
            if let Some((_, macro_len)) = match_category_macro_u16(body) {
                if macro_len < body.len() {
                    let mut macro_part = Vec::with_capacity(macro_len + if has_neg { 1 } else { 0 });
                    if has_neg {
                        macro_part.push(b'!' as u16);
                    }
                    macro_part.extend_from_slice(&body[..macro_len]);
                    let mut rem = body[macro_len..].to_vec();
                    split_tokens.push(RawTok {
                        text: macro_part,
                        quoted_literal: false,
                    });
                    if !rem.is_empty() {
                        let rem_quoted = rem.len() >= 2 && rem[0] == q_ch && rem[rem.len() - 1] == q_ch;
                        if rem_quoted {
                            strip_outer_quotes_u16(&mut rem);
                        }
                        split_tokens.push(RawTok {
                            text: rem,
                            quoted_literal: rem_quoted,
                        });
                    }
                    continue;
                }
            }
        }
        split_tokens.push(tok);
    }

    // Pack into a contiguous UTF-16 buffer + span descriptors.
    let total_u16: usize = split_tokens.iter().map(|t| t.text.len()).sum();
    let mut text_buf = Vec::with_capacity(total_u16);
    let mut spans = Vec::with_capacity(split_tokens.len());
    for t in split_tokens {
        let offset = text_buf.len() as u32;
        let len = t.text.len() as u32;
        text_buf.extend_from_slice(&t.text);
        spans.push(TokenSpan {
            offset,
            len,
            quoted: if t.quoted_literal { 1 } else { 0 },
            _pad: [0; 3],
        });
    }
    TokenizedQuery { text_buf, spans }
}

// ── Calendar date-span & date-modifier parser ────────────────────────────────

pub fn days_in_month(year: i32, month: i32) -> i32 {
    const DAYS: [i32; 12] = [31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31];
    if !(1..=12).contains(&month) {
        return 31;
    }
    if month == 2 {
        let leap = (year % 4 == 0 && year % 100 != 0) || (year % 400 == 0);
        return if leap { 29 } else { 28 };
    }
    DAYS[(month - 1) as usize]
}

#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
#[repr(C)]
pub struct DateSpan {
    pub start_year: u16,
    pub start_month: u16,
    pub start_day: u16,
    pub end_year: u16,
    pub end_month: u16,
    pub end_day: u16,
}

pub const DATE_MOD_INVALID: i32 = 0;
pub const DATE_MOD_TODAY: i32 = 1;
pub const DATE_MOD_YESTERDAY: i32 = 2;
pub const DATE_MOD_THIS_WEEK: i32 = 3;
pub const DATE_MOD_THIS_MONTH: i32 = 4;
pub const DATE_MOD_THIS_YEAR: i32 = 5;
pub const DATE_MOD_LAST_7_DAYS: i32 = 6;
pub const DATE_MOD_LAST_30_DAYS: i32 = 7;
pub const DATE_MOD_RANGE: i32 = 8;
pub const DATE_MOD_COMPARE: i32 = 9;

pub const CMP_OP_EQUAL: i32 = 0;
pub const CMP_OP_GREATER: i32 = 1;
pub const CMP_OP_GREATER_EQUAL: i32 = 2;
pub const CMP_OP_LESS: i32 = 3;
pub const CMP_OP_LESS_EQUAL: i32 = 4;
pub const CMP_OP_RANGE: i32 = 5;

#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
#[repr(C)]
pub struct ParsedDateModifier {
    pub kind: i32,
    pub op: i32,
    pub span1: DateSpan,
    pub span2: DateSpan,
}

pub fn parse_explicit_date_span_u16(text: &[u16]) -> Option<DateSpan> {
    if text.is_empty() {
        return None;
    }
    let mut parts = [0i32; 3];
    let mut part_count = 0usize;
    let mut start = 0usize;

    while start < text.len() {
        let sep = text[start..]
            .iter()
            .position(|&c| c == b'-' as u16 || c == b'/' as u16 || c == b'.' as u16)
            .map(|d| start + d)
            .unwrap_or(text.len());
        let seg = &text[start..sep];
        if seg.is_empty() || part_count >= 3 {
            return None;
        }
        let mut val = 0i32;
        for &ch in seg {
            if ch < b'0' as u16 || ch > b'9' as u16 {
                return None;
            }
            val = val * 10 + (ch - b'0' as u16) as i32;
            if val > 9999 {
                return None;
            }
        }
        parts[part_count] = val;
        part_count += 1;
        start = sep + 1;
    }

    if part_count == 0 {
        return None;
    }
    let year = parts[0];
    if !(1970..=2100).contains(&year) {
        return None;
    }
    let y = year as u16;
    if part_count == 1 {
        Some(DateSpan { start_year: y, start_month: 1, start_day: 1, end_year: y, end_month: 12, end_day: 31 })
    } else if part_count == 2 {
        let month = parts[1];
        if !(1..=12).contains(&month) {
            return None;
        }
        let md = days_in_month(year, month) as u16;
        Some(DateSpan {
            start_year: y,
            start_month: month as u16,
            start_day: 1,
            end_year: y,
            end_month: month as u16,
            end_day: md,
        })
    } else {
        let month = parts[1];
        let day = parts[2];
        if !(1..=12).contains(&month) {
            return None;
        }
        let md = days_in_month(year, month);
        if day < 1 || day > md {
            return None;
        }
        Some(DateSpan {
            start_year: y,
            start_month: month as u16,
            start_day: day as u16,
            end_year: y,
            end_month: month as u16,
            end_day: day as u16,
        })
    }
}

pub fn parse_date_modifier_u16(spec: &[u16]) -> ParsedDateModifier {
    if spec.is_empty() {
        return ParsedDateModifier::default();
    }
    let lower: Vec<u16> = spec.iter().map(|&c| fast_ascii_lower_u16(c)).collect();

    if eq_prefix_nocase_u16(&lower, "today") {
        return ParsedDateModifier { kind: DATE_MOD_TODAY, ..Default::default() };
    }
    if eq_prefix_nocase_u16(&lower, "yesterday") {
        return ParsedDateModifier { kind: DATE_MOD_YESTERDAY, ..Default::default() };
    }
    if eq_prefix_nocase_u16(&lower, "thisweek") || eq_prefix_nocase_u16(&lower, "week") {
        return ParsedDateModifier { kind: DATE_MOD_THIS_WEEK, ..Default::default() };
    }
    if eq_prefix_nocase_u16(&lower, "thismonth") || eq_prefix_nocase_u16(&lower, "month") {
        return ParsedDateModifier { kind: DATE_MOD_THIS_MONTH, ..Default::default() };
    }
    if eq_prefix_nocase_u16(&lower, "thisyear") || eq_prefix_nocase_u16(&lower, "year") {
        return ParsedDateModifier { kind: DATE_MOD_THIS_YEAR, ..Default::default() };
    }
    if eq_prefix_nocase_u16(&lower, "last7days")
        || eq_prefix_nocase_u16(&lower, "pastweek")
        || eq_prefix_nocase_u16(&lower, "7d")
    {
        return ParsedDateModifier { kind: DATE_MOD_LAST_7_DAYS, ..Default::default() };
    }
    if eq_prefix_nocase_u16(&lower, "last30days")
        || eq_prefix_nocase_u16(&lower, "pastmonth")
        || eq_prefix_nocase_u16(&lower, "30d")
    {
        return ParsedDateModifier { kind: DATE_MOD_LAST_30_DAYS, ..Default::default() };
    }

    // Range syntax: `..` or `~`
    let dotdot = lower.windows(2).position(|w| w[0] == b'.' as u16 && w[1] == b'.' as u16);
    let range_hit = match dotdot {
        Some(pos) => Some((pos, 2usize)),
        None => lower.iter().position(|&c| c == b'~' as u16).map(|pos| (pos, 1usize)),
    };
    if let Some((pos, sep_len)) = range_hit {
        let Some(s1) = parse_explicit_date_span_u16(&lower[..pos]) else {
            return ParsedDateModifier::default();
        };
        let Some(s2) = parse_explicit_date_span_u16(&lower[pos + sep_len..]) else {
            return ParsedDateModifier::default();
        };
        return ParsedDateModifier {
            kind: DATE_MOD_RANGE,
            op: CMP_OP_RANGE,
            span1: s1,
            span2: s2,
        };
    }

    let (op, rest) = if lower.len() >= 2 && lower[0] == b'>' as u16 && lower[1] == b'=' as u16 {
        (CMP_OP_GREATER_EQUAL, &lower[2..])
    } else if lower.len() >= 2 && lower[0] == b'<' as u16 && lower[1] == b'=' as u16 {
        (CMP_OP_LESS_EQUAL, &lower[2..])
    } else if lower[0] == b'>' as u16 {
        (CMP_OP_GREATER, &lower[1..])
    } else if lower[0] == b'<' as u16 {
        (CMP_OP_LESS, &lower[1..])
    } else if lower[0] == b'=' as u16 {
        (CMP_OP_EQUAL, &lower[1..])
    } else {
        (CMP_OP_EQUAL, &lower[..])
    };

    let Some(span) = parse_explicit_date_span_u16(rest) else {
        return ParsedDateModifier::default();
    };
    ParsedDateModifier {
        kind: DATE_MOD_COMPARE,
        op,
        span1: span,
        span2: DateSpan::default(),
    }
}

// ── Locale-independent size filter parser ────────────────────────────────────

#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
#[repr(C)]
pub struct ParsedSizeClause {
    pub op: i32,
    pub min_bytes: u64,
    pub max_bytes: u64,
}

fn parse_ascii_f64_prefix(s: &[u16]) -> (f64, usize) {
    let mut i = 0usize;
    while i < s.len() && is_wspace_u16(s[i]) {
        i += 1;
    }
    let start = i;
    if i < s.len() && (s[i] == b'+' as u16 || s[i] == b'-' as u16) {
        i += 1;
    }
    let mut has_digits = false;
    while i < s.len() && s[i] >= b'0' as u16 && s[i] <= b'9' as u16 {
        has_digits = true;
        i += 1;
    }
    if i < s.len() && s[i] == b'.' as u16 {
        let dot = i;
        i += 1;
        let mut frac_digits = false;
        while i < s.len() && s[i] >= b'0' as u16 && s[i] <= b'9' as u16 {
            frac_digits = true;
            has_digits = true;
            i += 1;
        }
        if !frac_digits && !has_digits {
            i = dot;
        }
    }
    if !has_digits {
        return (0.0, 0);
    }
    if i < s.len() && (s[i] == b'e' as u16 || s[i] == b'E' as u16) {
        let exp_save = i;
        i += 1;
        if i < s.len() && (s[i] == b'+' as u16 || s[i] == b'-' as u16) {
            i += 1;
        }
        let mut exp_digits = false;
        while i < s.len() && s[i] >= b'0' as u16 && s[i] <= b'9' as u16 {
            exp_digits = true;
            i += 1;
        }
        if !exp_digits {
            i = exp_save;
        }
    }
    let mut buf = Vec::with_capacity(i - start);
    for &c in &s[start..i] {
        buf.push(c as u8);
    }
    match core::str::from_utf8(&buf).ok().and_then(|t| t.parse::<f64>().ok()) {
        Some(v) => (v, i),
        None => (0.0, 0),
    }
}

pub fn parse_size_value_u16(expr: &[u16]) -> u64 {
    if eq_prefix_nocase_u16(expr, "empty") || eq_prefix_nocase_u16(expr, "0") {
        return 0;
    }
    if eq_prefix_nocase_u16(expr, "tiny") {
        return 10 * 1024;
    }
    if eq_prefix_nocase_u16(expr, "small") {
        return 100 * 1024;
    }
    if eq_prefix_nocase_u16(expr, "medium") {
        return 1024 * 1024;
    }
    if eq_prefix_nocase_u16(expr, "large") {
        return 16 * 1024 * 1024;
    }
    if eq_prefix_nocase_u16(expr, "huge") || eq_prefix_nocase_u16(expr, "gigantic") {
        return 128 * 1024 * 1024;
    }
    let (num, idx) = parse_ascii_f64_prefix(expr);
    let unit = &expr[idx..];
    let multiplier: u64 = if eq_prefix_nocase_u16(unit, "kb") || eq_prefix_nocase_u16(unit, "k") {
        1024
    } else if eq_prefix_nocase_u16(unit, "mb") || eq_prefix_nocase_u16(unit, "m") {
        1024 * 1024
    } else if eq_prefix_nocase_u16(unit, "gb") || eq_prefix_nocase_u16(unit, "g") {
        1024 * 1024 * 1024
    } else if eq_prefix_nocase_u16(unit, "tb") || eq_prefix_nocase_u16(unit, "t") {
        1024 * 1024 * 1024 * 1024
    } else {
        1
    };
    let scaled = num * multiplier as f64;
    if !scaled.is_finite() || scaled <= 0.0 {
        0
    } else if scaled >= u64::MAX as f64 {
        u64::MAX
    } else {
        scaled as u64
    }
}

pub fn parse_size_clause_u16(spec: &[u16]) -> ParsedSizeClause {
    let dotdot = spec.windows(2).position(|w| w[0] == b'.' as u16 && w[1] == b'.' as u16);
    let dash = if dotdot.is_none() && spec.len() > 2 && spec[0] != b'-' as u16 {
        spec[1..].iter().position(|&c| c == b'-' as u16).map(|d| d + 1)
    } else {
        None
    };

    if dotdot.is_some() || dash.is_some() {
        let (split_pos, sep_len) = match dotdot {
            Some(p) => (p, 2usize),
            None => (dash.unwrap_or(0), 1usize),
        };
        let mut a = parse_size_value_u16(&spec[..split_pos]);
        let mut b = parse_size_value_u16(&spec[split_pos + sep_len..]);
        if b < a {
            core::mem::swap(&mut a, &mut b);
        }
        return ParsedSizeClause { op: CMP_OP_RANGE, min_bytes: a, max_bytes: b };
    }

    if spec.len() >= 2 && spec[0] == b'>' as u16 && spec[1] == b'=' as u16 {
        return ParsedSizeClause {
            op: CMP_OP_GREATER_EQUAL,
            min_bytes: parse_size_value_u16(&spec[2..]),
            max_bytes: u64::MAX,
        };
    }
    if spec.len() >= 2 && spec[0] == b'<' as u16 && spec[1] == b'=' as u16 {
        return ParsedSizeClause {
            op: CMP_OP_LESS_EQUAL,
            min_bytes: parse_size_value_u16(&spec[2..]),
            max_bytes: u64::MAX,
        };
    }
    if spec.first() == Some(&(b'>' as u16)) {
        return ParsedSizeClause {
            op: CMP_OP_GREATER,
            min_bytes: parse_size_value_u16(&spec[1..]),
            max_bytes: u64::MAX,
        };
    }
    if spec.first() == Some(&(b'<' as u16)) {
        return ParsedSizeClause {
            op: CMP_OP_LESS,
            min_bytes: parse_size_value_u16(&spec[1..]),
            max_bytes: u64::MAX,
        };
    }
    if spec.first() == Some(&(b'=' as u16)) {
        return ParsedSizeClause {
            op: CMP_OP_EQUAL,
            min_bytes: parse_size_value_u16(&spec[1..]),
            max_bytes: u64::MAX,
        };
    }

    if eq_prefix_nocase_u16(spec, "empty") {
        return ParsedSizeClause { op: CMP_OP_EQUAL, min_bytes: 0, max_bytes: u64::MAX };
    }
    if eq_prefix_nocase_u16(spec, "tiny") {
        return ParsedSizeClause { op: CMP_OP_RANGE, min_bytes: 1, max_bytes: 10 * 1024 };
    }
    if eq_prefix_nocase_u16(spec, "small") {
        return ParsedSizeClause { op: CMP_OP_RANGE, min_bytes: 10 * 1024, max_bytes: 100 * 1024 };
    }
    if eq_prefix_nocase_u16(spec, "medium") {
        return ParsedSizeClause { op: CMP_OP_RANGE, min_bytes: 100 * 1024, max_bytes: 16 * 1024 * 1024 };
    }
    if eq_prefix_nocase_u16(spec, "large") {
        return ParsedSizeClause { op: CMP_OP_RANGE, min_bytes: 16 * 1024 * 1024, max_bytes: 128 * 1024 * 1024 };
    }
    if eq_prefix_nocase_u16(spec, "huge") || eq_prefix_nocase_u16(spec, "gigantic") {
        return ParsedSizeClause { op: CMP_OP_GREATER_EQUAL, min_bytes: 128 * 1024 * 1024, max_bytes: u64::MAX };
    }
    ParsedSizeClause {
        op: CMP_OP_EQUAL,
        min_bytes: parse_size_value_u16(spec),
        max_bytes: u64::MAX,
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    fn u16s(s: &str) -> Vec<u16> {
        s.encode_utf16().collect()
    }

    fn decode_tokens(t: &TokenizedQuery) -> Vec<(String, bool)> {
        t.spans
            .iter()
            .map(|sp| {
                let s = &t.text_buf[sp.offset as usize..(sp.offset + sp.len) as usize];
                (String::from_utf16_lossy(s), sp.quoted != 0)
            })
            .collect()
    }

    #[test]
    fn tokenize_macros_pipes_and_fw_colons() {
        let q = u16s("文档：合同 *.log;*.txt 苏州|无锡 ext:a|b \"hello world\"");
        let got = decode_tokens(&tokenize_and_expand_query_u16(&q));
        assert_eq!(
            got,
            vec![
                ("文档:".into(), false),
                ("合同".into(), false),
                ("*.log".into(), false),
                ("|".into(), false),
                ("*.txt".into(), false),
                ("苏州".into(), false),
                ("|".into(), false),
                ("无锡".into(), false),
                ("ext:a|b".into(), false),
                ("hello world".into(), true),
            ]
        );
        assert_eq!(find_fullwidth_operator_colon_u16(&u16s("文档内容：abc")), Some(4));
        assert_eq!(find_fullwidth_operator_colon_u16(&u16s("unknown：abc")), None);
        assert_eq!(match_category_macro_u16(&u16s("!doc:")), None);
        assert_eq!(match_category_macro_u16(&u16s("CODE:rs")), Some((MACRO_CODE, 5)));
        assert!(macro_extensions_nul(MACRO_DOC).unwrap().starts_with(b"doc\0docx\0"));
        assert_eq!(
            macro_extensions_nul(MACRO_CODE).unwrap().split(|&b| b == 0).count(),
            92
        );
    }

    #[test]
    fn dates_and_sizes() {
        assert_eq!(days_in_month(2024, 2), 29);
        assert_eq!(days_in_month(2026, 2), 28);
        let d = parse_date_modifier_u16(&u16s("2026-09-01..2026-09"));
        assert_eq!(d.kind, DATE_MOD_RANGE);
        assert_eq!(d.span1, DateSpan { start_year: 2026, start_month: 9, start_day: 1, end_year: 2026, end_month: 9, end_day: 1 });
        assert_eq!(d.span2, DateSpan { start_year: 2026, start_month: 9, start_day: 1, end_year: 2026, end_month: 9, end_day: 30 });
        assert_eq!(parse_date_modifier_u16(&u16s("7d")).kind, DATE_MOD_LAST_7_DAYS);
        assert_eq!(parse_date_modifier_u16(&u16s(">2026-02-29")).kind, DATE_MOD_INVALID);

        assert_eq!(parse_size_clause_u16(&u16s("10MB-1MB")), ParsedSizeClause { op: CMP_OP_RANGE, min_bytes: 1024 * 1024, max_bytes: 10 * 1024 * 1024 });
        assert_eq!(parse_size_clause_u16(&u16s(">=1.5gb")), ParsedSizeClause { op: CMP_OP_GREATER_EQUAL, min_bytes: 1_610_612_736, max_bytes: u64::MAX });
        assert_eq!(parse_size_clause_u16(&u16s("small")), ParsedSizeClause { op: CMP_OP_RANGE, min_bytes: 10 * 1024, max_bytes: 100 * 1024 });
        assert_eq!(parse_size_clause_u16(&u16s("-5mb")).min_bytes, 0);
    }
}
