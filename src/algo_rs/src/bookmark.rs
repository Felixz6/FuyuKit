#![forbid(unsafe_code)]
//! Pure Rust offline browser bookmark helpers and multi-term relevance scorer.
//!
//! Replaces untrusted-input URL/MIME/URI checks, query conflict detection,
//! Chromium profile filtering, and bulk bookmark ranking from
//! `src/search/BrowserBookmarkIndex.cpp`, reusing `crate::search_text` with
//! zero external dependencies and zero `unsafe`.

use crate::search_text::{compact_alpha_num_lower, match_word_boundary_prefix};

const MAX_SCORE_WORDS: usize = 20;

#[inline]
fn is_c_space(b: u8) -> bool {
    matches!(b, b' ' | b'\t' | b'\n' | 0x0B | 0x0C | b'\r')
}

#[inline]
fn trim_ascii(mut s: &[u8]) -> &[u8] {
    while let Some(&b) = s.first() {
        if is_c_space(b) {
            s = &s[1..];
        } else {
            break;
        }
    }
    while let Some(&b) = s.last() {
        if is_c_space(b) {
            s = &s[..s.len() - 1];
        } else {
            break;
        }
    }
    s
}

#[inline]
fn to_lower_ascii(s: &[u8]) -> Vec<u8> {
    s.iter().map(|&b| b.to_ascii_lowercase()).collect()
}

#[inline]
fn find_bytes(hay: &[u8], needle: &[u8]) -> Option<usize> {
    if needle.is_empty() {
        return Some(0);
    }
    if needle.len() > hay.len() {
        return None;
    }
    hay.windows(needle.len()).position(|w| w == needle)
}

#[inline]
fn contains_bytes(hay: &[u8], needle: &[u8]) -> bool {
    find_bytes(hay, needle).is_some()
}

#[inline]
fn starts_with_ascii_ci(s: &[u8], prefix: &[u8]) -> bool {
    if s.len() < prefix.len() {
        return false;
    }
    s.iter()
        .zip(prefix.iter())
        .all(|(&a, &b)| a.to_ascii_lowercase() == b.to_ascii_lowercase())
}

/// Validates that `url` is a safe HTTP/HTTPS URL (length 10..=2048, no control chars).
pub fn is_safe_http_url(url: &[u8]) -> bool {
    if url.len() < 10 || url.len() > 2048 {
        return false;
    }
    if !starts_with_ascii_ci(url, b"https://") && !starts_with_ascii_ci(url, b"http://") {
        return false;
    }
    url.iter().all(|&c| c >= 0x20 && c != 0x7F)
}

/// Extracts lowercase host from an already-lowercased URL slice.
pub fn extract_host_lower_from_lower_url(url_lower: &[u8]) -> Vec<u8> {
    let Some(scheme_end) = find_bytes(url_lower, b"://") else {
        return Vec::new();
    };
    let host_start = scheme_end + 3;
    if host_start >= url_lower.len() {
        return Vec::new();
    }
    let rel_end = url_lower[host_start..]
        .iter()
        .position(|&b| matches!(b, b'/' | b'?' | b'#' | b':' | b'@'));
    let host_end = match rel_end {
        Some(rel) => host_start + rel,
        None => url_lower.len(),
    };
    if host_end <= host_start {
        return Vec::new();
    }
    url_lower[host_start..host_end].to_vec()
}

/// Extracts normalized lowercase origin ending in `/` (e.g. `https://example.com/`).
pub fn extract_origin_lower(url: &[u8]) -> Vec<u8> {
    if !is_safe_http_url(url) {
        return Vec::new();
    }
    let Some(scheme_end) = find_bytes(url, b"://") else {
        return Vec::new();
    };
    let host_start = scheme_end + 3;
    if host_start >= url.len() {
        return Vec::new();
    }
    let rel_end = url[host_start..]
        .iter()
        .position(|&b| matches!(b, b'/' | b'?' | b'#'));
    let origin_end = match rel_end {
        Some(rel) => host_start + rel,
        None => url.len(),
    };
    if origin_end <= host_start {
        return Vec::new();
    }
    let mut out = Vec::with_capacity(origin_end + 1);
    for &b in &url[..origin_end] {
        out.push(b.to_ascii_lowercase());
    }
    out.push(b'/');
    out
}

/// Builds origin fallback prefixes for favicon B-Tree range queries.
pub fn build_origin_fallback_prefixes(origin_lower: &[u8]) -> Vec<Vec<u8>> {
    let mut prefixes = Vec::new();
    if origin_lower.is_empty() {
        return prefixes;
    }
    prefixes.push(origin_lower.to_vec());

    let Some(scheme_end) = find_bytes(origin_lower, b"://") else {
        return prefixes;
    };
    let scheme = &origin_lower[..scheme_end + 3];
    let mut host = &origin_lower[scheme_end + 3..];
    if host.last() == Some(&b'/') {
        host = &host[..host.len() - 1];
    }
    if let Some(colon) = host.iter().position(|&b| b == b':') {
        host = &host[..colon];
    }
    if let Some(first_dot) = host.iter().position(|&b| b == b'.') {
        let parent_host = &host[first_dot + 1..];
        let push_origin = |out: &mut Vec<Vec<u8>>, www: bool, h: &[u8]| {
            let mut v = Vec::with_capacity(scheme.len() + if www { 4 } else { 0 } + h.len() + 1);
            v.extend_from_slice(scheme);
            if www {
                v.extend_from_slice(b"www.");
            }
            v.extend_from_slice(h);
            v.push(b'/');
            out.push(v);
        };
        if parent_host.contains(&b'.') {
            if host.starts_with(b"www.") {
                push_origin(&mut prefixes, false, parent_host);
            } else {
                push_origin(&mut prefixes, true, parent_host);
                push_origin(&mut prefixes, false, parent_host);
            }
        } else if !host.starts_with(b"www.") {
            push_origin(&mut prefixes, true, host);
        }
    }
    prefixes
}

/// Detects MIME type from favicon blob magic bytes; returns NUL-terminated static ASCII slice.
pub fn detect_image_mime_cstr(data: &[u8]) -> Option<&'static [u8]> {
    if data.len() < 4 {
        return None;
    }
    if data.len() >= 8 && data[0] == 0x89 && &data[1..4] == b"PNG" {
        return Some(b"image/png\0");
    }
    if data.len() >= 12 && &data[0..4] == b"RIFF" && &data[8..12] == b"WEBP" {
        return Some(b"image/webp\0");
    }
    if data[0] == 0xFF && data[1] == 0xD8 && data[2] == 0xFF {
        return Some(b"image/jpeg\0");
    }
    if data[0] == 0x00 && data[1] == 0x00 && data[2] == 0x01 && data[3] == 0x00 {
        return Some(b"image/x-icon\0");
    }
    if data.len() >= 6 && &data[0..4] == b"GIF8" {
        return Some(b"image/gif\0");
    }
    None
}

/// Builds a `file:///` SQLite URI from a UTF-8 filesystem path and optional query flags.
pub fn build_sqlite_file_uri(utf8_path: &[u8], query_flags: &[u8]) -> Vec<u8> {
    const HEX: &[u8; 16] = b"0123456789ABCDEF";
    let mut encoded = Vec::with_capacity(utf8_path.len() + query_flags.len() + 32);
    encoded.extend_from_slice(b"file:///");
    for &ch in utf8_path {
        if ch == b'\\' {
            encoded.push(b'/');
        } else if matches!(ch, b'?' | b'#' | b'%' | b' ') {
            encoded.push(b'%');
            encoded.push(HEX[((ch >> 4) & 0x0F) as usize]);
            encoded.push(HEX[(ch & 0x0F) as usize]);
        } else {
            encoded.push(ch);
        }
    }
    if !query_flags.is_empty() {
        encoded.push(b'?');
        encoded.extend_from_slice(query_flags);
    }
    encoded
}

/// Returns `true` if the lowercased Chromium profile subdir should be skipped.
pub fn should_skip_chromium_profile_subdir(lower_dir_name: &[u8]) -> bool {
    if lower_dir_name.is_empty() || lower_dir_name == b"default" {
        return true;
    }
    const SKIPPED: &[&[u8]] = &[
        b"system profile",
        b"guest profile",
        b"snapshots",
        b"crashpad",
        b"shadercache",
        b"grshadercache",
        b"graphite dawn cache",
        b"optguideondevicemodel",
        b"widevinecdm",
        b"pnacl",
        b"subresource filter",
    ];
    SKIPPED.contains(&lower_dir_name)
}

fn match_colon_prefix_len(trimmed: &[u8], ascii_prefix: &[u8]) -> usize {
    if trimmed.len() <= ascii_prefix.len() {
        return 0;
    }
    if !starts_with_ascii_ci(trimmed, ascii_prefix) {
        return 0;
    }
    let pos = ascii_prefix.len();
    if trimmed[pos] == b':' {
        return pos + 1;
    }
    if pos + 3 <= trimmed.len()
        && trimmed[pos] == 0xEF
        && trimmed[pos + 1] == 0xBC
        && trimmed[pos + 2] == 0x9A
    {
        return pos + 3;
    }
    0
}

/// Parses `bm:` / `b:` (ASCII or fullwidth colon) bookmark prefixes without stealing `b:\...` or `b foo`.
pub fn parse_bookmark_query(raw_query: &[u8]) -> (bool, Vec<u8>) {
    let trimmed = trim_ascii(raw_query);
    let bm_len = match_colon_prefix_len(trimmed, b"bm");
    if bm_len > 0 {
        return (true, trim_ascii(&trimmed[bm_len..]).to_vec());
    }
    let b_len = match_colon_prefix_len(trimmed, b"b");
    if b_len > 0 {
        if b_len == 2 && trimmed.len() >= 3 && (trimmed[2] == b'\\' || trimmed[2] == b'/') {
            return (false, trimmed.to_vec());
        }
        return (true, trim_ascii(&trimmed[b_len..]).to_vec());
    }
    (false, trimmed.to_vec())
}

/// Determines whether bookmarks may be mixed into a general search query without syntax conflicts.
pub fn should_mix_bookmarks_in_general_query(raw_query: &[u8]) -> bool {
    let trimmed = trim_ascii(raw_query);
    if trimmed.len() < 2 {
        return false;
    }
    if trimmed.contains(&b'\\') {
        return false;
    }
    if trimmed[0].is_ascii_alphabetic() && trimmed[1] == b':' {
        return false;
    }
    let low = to_lower_ascii(trimmed);
    // "内容:" in UTF-8
    if contains_bytes(&low, "\u{5185}\u{5BB9}:".as_bytes()) {
        return false;
    }
    const FILE_OPS: &[&[u8]] = &[
        b"content:", b"c:", b"ext:", b"path:", b"parent:", b"p:", b"file:", b"folder:", b"dir:",
        b"size:", b"dm:", b"date:", b"modified:", b"regex:", b"r:", b"case:", b"cs:", b"exact:",
        b"app:", b"cmd:", b"bm:", b"set:", b"setting:", b"settings:",
    ];
    for &op in FILE_OPS {
        let mut search_from = 0usize;
        while search_from + op.len() <= low.len() {
            let Some(rel) = find_bytes(&low[search_from..], op) else {
                break;
            };
            let pos = search_from + rel;
            if pos == 0 || is_c_space(low[pos - 1]) {
                return false;
            }
            search_from = pos + 1;
        }
    }
    if trimmed.contains(&b'*') || trimmed.contains(&b'?') {
        return false;
    }
    true
}

pub fn split_terms_lower(query: &[u8]) -> Vec<Vec<u8>> {
    let mut terms = Vec::new();
    let mut i = 0usize;
    while i < query.len() {
        while i < query.len() && is_c_space(query[i]) {
            i += 1;
        }
        if i >= query.len() {
            break;
        }
        let start = i;
        while i < query.len() && !is_c_space(query[i]) {
            i += 1;
        }
        terms.push(to_lower_ascii(&query[start..i]));
    }
    terms
}

/// Borrowed pre-normalized bookmark entry fields for zero-copy bulk scoring.
pub struct BookmarkScoreView<'a> {
    pub title_lower: &'a [u8],
    pub title_acronym_lower: &'a [u8],
    pub title_words_lower: &'a [&'a [u8]],
    pub host_lower: &'a [u8],
    pub url_lower: &'a [u8],
    pub folder_lower: &'a [u8],
    pub folder_acronym_lower: &'a [u8],
    pub date_added_micros: u64,
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
#[repr(C)]
pub struct BookmarkScoreHit {
    pub index: u32,
    pub score: i32,
}

/// Scores, stably sorts, and truncates bookmark entries matching `query`.
pub fn score_and_rank_bookmarks(
    entries: &[BookmarkScoreView<'_>],
    query: &[u8],
    limit: usize,
    min_score: i32,
) -> Vec<BookmarkScoreHit> {
    let terms = split_terms_lower(query);
    let cap = if limit == 0 { 50 } else { limit.min(200) };

    let terms_compact: Vec<(Vec<u8>, bool)> = terms
        .iter()
        .map(|t| {
            let c = compact_alpha_num_lower(t);
            let pure_ascii = !c.is_empty() && c.iter().all(|&b| b < 0x80);
            (c, pure_ascii)
        })
        .collect();

    let mut hits: Vec<(BookmarkScoreHit, u64)> = Vec::with_capacity(entries.len().min(256));
    let mut word_refs: [&[u8]; MAX_SCORE_WORDS] = [&[]; MAX_SCORE_WORDS];

    for (idx, item) in entries.iter().enumerate() {
        if terms.is_empty() {
            hits.push((
                BookmarkScoreHit {
                    index: idx as u32,
                    score: 50,
                },
                item.date_added_micros,
            ));
            continue;
        }

        let w_len = item.title_words_lower.len().min(MAX_SCORE_WORDS);
        for (wi, w) in item.title_words_lower.iter().take(w_len).enumerate() {
            word_refs[wi] = w;
        }

        let mut total_score = 0i32;
        let mut all_matched = true;
        for (ti, term) in terms.iter().enumerate() {
            let (ref term_compact, is_compact_ascii) = terms_compact[ti];
            let mut term_score = 0i32;

            if item.title_lower == term.as_slice() {
                term_score = 130;
            } else if item.title_lower.starts_with(term) {
                term_score = 105;
            } else if !item.title_acronym_lower.is_empty()
                && item.title_acronym_lower == term.as_slice()
            {
                term_score = 98;
            } else if is_compact_ascii {
                let wb = match_word_boundary_prefix(&word_refs[..w_len], term_compact);
                if wb.matched != 0 {
                    term_score = if wb.contiguous != 0
                        && (wb.covers_all_words != 0 || wb.full_last_word != 0)
                    {
                        92
                    } else {
                        82
                    };
                }
            }

            if term_score < 80 && contains_bytes(item.title_lower, term) {
                term_score = 80;
            }
            if term_score < 74 && !item.title_acronym_lower.is_empty() {
                if item.title_acronym_lower.starts_with(term) {
                    term_score = 74;
                } else if term.len() >= 2 && contains_bytes(item.title_acronym_lower, term) {
                    term_score = 62;
                }
            }
            if term_score < 72
                && !item.host_lower.is_empty()
                && contains_bytes(item.host_lower, term)
            {
                term_score = 72;
            }
            if term_score < 58 && contains_bytes(item.url_lower, term) {
                term_score = 58;
            }
            if term_score < 42 {
                if contains_bytes(item.folder_lower, term) {
                    term_score = 42;
                } else if term.len() >= 2
                    && !item.folder_acronym_lower.is_empty()
                    && contains_bytes(item.folder_acronym_lower, term)
                {
                    term_score = 38;
                }
            }

            if term_score == 0 {
                all_matched = false;
                break;
            }
            total_score = total_score.saturating_add(term_score);
        }

        if all_matched && total_score >= min_score {
            hits.push((
                BookmarkScoreHit {
                    index: idx as u32,
                    score: total_score,
                },
                item.date_added_micros,
            ));
        }
    }

    hits.sort_by(|a, b| b.0.score.cmp(&a.0.score).then_with(|| b.1.cmp(&a.1)));
    hits.truncate(cap);
    hits.into_iter().map(|(h, _)| h).collect()
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn url_origin_mime_uri_and_query_guards() {
        assert!(is_safe_http_url(b"https://github.com/Felixz6/FuyuKit"));
        assert!(is_safe_http_url(b"http://localhost:3000"));
        assert!(!is_safe_http_url(b"javascript:alert(1)"));
        assert!(!is_safe_http_url(b"file:///C:/Windows/win.ini"));
        assert!(!is_safe_http_url(b"https://example.com/\x01bad"));

        assert_eq!(
            extract_host_lower_from_lower_url(b"https://example.com:8443/path?a=1"),
            b"example.com"
        );
        assert_eq!(
            extract_origin_lower(b"https://ZhuanLan.Zhihu.com/p/123?a=1#top"),
            b"https://zhuanlan.zhihu.com/"
        );
        assert_eq!(
            build_origin_fallback_prefixes(b"https://zhuanlan.zhihu.com/"),
            vec![
                b"https://zhuanlan.zhihu.com/".to_vec(),
                b"https://www.zhihu.com/".to_vec(),
                b"https://zhihu.com/".to_vec(),
            ]
        );
        assert_eq!(
            build_origin_fallback_prefixes(b"https://example.com/"),
            vec![
                b"https://example.com/".to_vec(),
                b"https://www.example.com/".to_vec(),
            ]
        );

        assert_eq!(
            detect_image_mime_cstr(b"\x89PNG\r\n\x1a\n"),
            Some(&b"image/png\0"[..])
        );
        assert_eq!(
            detect_image_mime_cstr(b"RIFF1234WEBP"),
            Some(&b"image/webp\0"[..])
        );
        assert_eq!(detect_image_mime_cstr(b"\xFF\xD8\xFF\xE0"), Some(&b"image/jpeg\0"[..]));
        assert_eq!(detect_image_mime_cstr(b"\x00\x00\x01\x00"), Some(&b"image/x-icon\0"[..]));
        assert_eq!(detect_image_mime_cstr(b"GIF89a"), Some(&b"image/gif\0"[..]));
        assert_eq!(detect_image_mime_cstr(b"HTML"), None);

        assert_eq!(
            build_sqlite_file_uri(br"C:\Users\a b\c#1?x%2\Bookmarks", b"mode=ro&nolock=1"),
            b"file:///C:/Users/a%20b/c%231%3Fx%252/Bookmarks?mode=ro&nolock=1"
        );

        assert!(should_skip_chromium_profile_subdir(b"default"));
        assert!(should_skip_chromium_profile_subdir(b"system profile"));
        assert!(!should_skip_chromium_profile_subdir(b"profile 10"));

        assert_eq!(parse_bookmark_query(b"bm:github"), (true, b"github".to_vec()));
        assert_eq!(parse_bookmark_query(b"BM:  "), (true, b"".to_vec()));
        assert_eq!(parse_bookmark_query(b"b:github"), (true, b"github".to_vec()));
        assert_eq!(
            parse_bookmark_query("b\u{FF1A}知乎".as_bytes()),
            (true, "知乎".as_bytes().to_vec())
        );
        assert_eq!(
            parse_bookmark_query(br"b:\foo\bar.txt"),
            (false, br"b:\foo\bar.txt".to_vec())
        );
        assert_eq!(parse_bookmark_query(b"b github"), (false, b"b github".to_vec()));

        assert!(should_mix_bookmarks_in_general_query(b"github"));
        assert!(!should_mix_bookmarks_in_general_query(b"a"));
        assert!(!should_mix_bookmarks_in_general_query(b"ext:pdf report"));
        assert!(!should_mix_bookmarks_in_general_query(b"foo content:bar"));
        assert!(!should_mix_bookmarks_in_general_query("内容:test".as_bytes()));
        assert!(!should_mix_bookmarks_in_general_query(br"C:\repo\FuyuKit"));
        assert!(!should_mix_bookmarks_in_general_query(b"*.png"));
    }

    #[test]
    fn score_and_rank_matches_acronym_boundary_and_stability() {
        let w_vscode: [&[u8]; 4] = [b"visual", b"studio", b"code", b"documentation"];
        let w_blbl: [&[u8]; 4] = [b"b", b"l", b"b", b"l"];
        let entries = [
            BookmarkScoreView {
                title_lower: "哔哩哔哩".as_bytes(),
                title_acronym_lower: b"blbl",
                title_words_lower: &w_blbl,
                host_lower: b"www.bilibili.com",
                url_lower: b"https://www.bilibili.com/",
                folder_lower: b"bar",
                folder_acronym_lower: b"b",
                date_added_micros: 1,
            },
            BookmarkScoreView {
                title_lower: b"visual studio code documentation",
                title_acronym_lower: b"vscd",
                title_words_lower: &w_vscode,
                host_lower: b"code.visualstudio.com",
                url_lower: b"https://code.visualstudio.com/docs",
                folder_lower: b"docs",
                folder_acronym_lower: b"d",
                date_added_micros: 2,
            },
        ];

        let blbl = score_and_rank_bookmarks(&entries, b"blbl", 10, 55);
        assert_eq!(blbl.len(), 1);
        assert_eq!(blbl[0].index, 0);
        assert_eq!(blbl[0].score, 98);

        let vs = score_and_rank_bookmarks(&entries, b"vscode", 10, 55);
        assert_eq!(vs.len(), 1);
        assert_eq!(vs[0].index, 1);
        assert_eq!(vs[0].score, 92);

        let all = score_and_rank_bookmarks(&entries, b"   ", 10, 999);
        assert_eq!(all.len(), 2);
        assert_eq!(all[0].index, 1); // newer date_added_micros first on score tie (50 == 50)
    }
}
