#![forbid(unsafe_code)]

//! Safe bounded streaming XML tokenizer, entity decoder, and OOXML/ODF/EPUB text extractor
//! built on top of our unified `zip::MemoryZip` reader.

use std::collections::HashSet;

use crate::zip::{scan_local_headers_entries, MemoryZip};

pub const MAX_DOC_UNCOMPRESSED_TOTAL_BYTES: usize = 48 * 1024 * 1024;
pub const MAX_SINGLE_XML_UNCOMPRESSED_BYTES: usize = 32 * 1024 * 1024;
pub const MAX_DOC_EXTRACTED_CHARS: usize = 15 * 1024 * 1024;

#[derive(Debug, Clone, Copy)]
pub struct XmlTag<'a> {
    pub local_lower: &'a str, // Note: caller compares ASCII case-insensitively via eq_ignore_ascii_case
    pub raw_local: &'a str,
    pub is_closing: bool,
    pub is_self_closing: bool,
    pub attr_start: usize,
    pub close_bracket: usize,
}

/// Safely parse an XML tag starting at byte offset `lt` (`xml[lt] == '<'`).
pub fn parse_xml_tag(xml: &str, lt: usize) -> Option<XmlTag<'_>> {
    let bytes = xml.as_bytes();
    if bytes.get(lt).copied()? != b'<' {
        return None;
    }
    let next = bytes.get(lt + 1).copied()?;
    if next == b'?' || next == b'!' {
        return None;
    }

    let mut pos = lt + 1;
    let is_closing = if bytes.get(pos).copied() == Some(b'/') {
        pos += 1;
        true
    } else {
        false
    };

    let name_start = pos;
    while let Some(&b) = bytes.get(pos) {
        if b.is_ascii_whitespace() || b == b'>' || b == b'/' {
            break;
        }
        pos += 1;
    }
    if pos == name_start {
        return None;
    }
    let full_name = &xml[name_start..pos];
    let local = match full_name.rfind(':') {
        Some(colon) => &full_name[colon + 1..],
        None => full_name,
    };
    let attr_start = pos;

    // Scan to closing '>' while honoring quoted attribute values.
    let mut quote = 0u8;
    let mut close_bracket = None;
    while let Some(&b) = bytes.get(pos) {
        if quote != 0 {
            if b == quote {
                quote = 0;
            }
        } else if b == b'"' || b == b'\'' {
            quote = b;
        } else if b == b'>' {
            close_bracket = Some(pos);
            break;
        }
        pos += 1;
    }
    let close = close_bracket?;
    let mut back = close;
    while back > attr_start && bytes[back - 1].is_ascii_whitespace() {
        back -= 1;
    }
    let is_self_closing = !is_closing && back > attr_start && bytes[back - 1] == b'/';

    Some(XmlTag {
        local_lower: local,
        raw_local: local,
        is_closing,
        is_self_closing,
        attr_start,
        close_bracket: close,
    })
}

/// Extract the raw (entity-encoded) attribute value whose local name matches `attr_name` (ASCII case-insensitive).
pub fn get_xml_attr<'a>(xml: &'a str, attr_start: usize, close_bracket: usize, attr_name: &str) -> Option<&'a str> {
    let bytes = xml.as_bytes();
    let end = close_bracket.min(bytes.len());
    let mut pos = attr_start.min(end);
    while pos < end {
        while pos < end && (bytes[pos].is_ascii_whitespace() || bytes[pos] == b'/') {
            pos += 1;
        }
        if pos >= end {
            break;
        }
        let name_start = pos;
        while pos < end && !bytes[pos].is_ascii_whitespace() && bytes[pos] != b'=' && bytes[pos] != b'/' {
            pos += 1;
        }
        let full_attr = &xml[name_start..pos];
        let local_attr = match full_attr.rfind(':') {
            Some(c) => &full_attr[c + 1..],
            None => full_attr,
        };
        while pos < end && bytes[pos].is_ascii_whitespace() {
            pos += 1;
        }
        if pos >= end || bytes[pos] != b'=' {
            continue;
        }
        pos += 1;
        while pos < end && bytes[pos].is_ascii_whitespace() {
            pos += 1;
        }
        if pos >= end {
            break;
        }
        let quote = bytes[pos];
        if quote != b'"' && quote != b'\'' {
            let val_start = pos;
            while pos < end && !bytes[pos].is_ascii_whitespace() {
                pos += 1;
            }
            if local_attr.eq_ignore_ascii_case(attr_name) || full_attr.eq_ignore_ascii_case(attr_name) {
                return Some(&xml[val_start..pos]);
            }
            continue;
        }
        pos += 1;
        let val_start = pos;
        while pos < end && bytes[pos] != quote {
            pos += 1;
        }
        let val = &xml[val_start..pos];
        if pos < end {
            pos += 1;
        }
        if local_attr.eq_ignore_ascii_case(attr_name) || full_attr.eq_ignore_ascii_case(attr_name) {
            return Some(val);
        }
    }
    None
}

/// Find the matching close tag `</local_name>` respecting nested open tags with the same local name.
/// Returns `(close_tag_lt, after_close_tag)`.
pub fn find_matching_close_tag(xml: &str, start: usize, local_name: &str) -> (usize, usize) {
    let mut pos = start;
    let mut depth = 1usize;
    while pos < xml.len() {
        let Some(rel) = xml[pos..].find('<') else {
            break;
        };
        let lt = pos + rel;
        if xml[lt..].starts_with("<!--") {
            pos = match xml[lt + 4..].find("-->") {
                Some(cc) => lt + 4 + cc + 3,
                None => xml.len(),
            };
            continue;
        }
        if xml[lt..].starts_with("<![CDATA[") {
            pos = match xml[lt + 9..].find("]]>") {
                Some(cc) => lt + 9 + cc + 3,
                None => xml.len(),
            };
            continue;
        }
        let Some(tag) = parse_xml_tag(xml, lt) else {
            pos = lt + 1;
            continue;
        };
        if tag.local_lower.eq_ignore_ascii_case(local_name) {
            if tag.is_closing {
                depth -= 1;
                if depth == 0 {
                    return (lt, tag.close_bracket + 1);
                }
            } else if !tag.is_self_closing {
                depth += 1;
            }
        }
        pos = tag.close_bracket + 1;
    }
    (xml.len(), xml.len())
}

/// Decode XML character entities and append UTF-8 text to `out`.
pub fn append_xml_decoded(src: &str, out: &mut String) {
    if !src.contains('&') {
        out.push_str(src);
        return;
    }
    let bytes = src.as_bytes();
    let mut i = 0usize;
    while i < bytes.len() {
        if bytes[i] == b'&' {
            if let Some(rel) = src[i + 1..].find(';') {
                if rel > 0 && rel <= 12 {
                    let ent = &src[i + 1..i + 1 + rel];
                    if let Some(ch) = decode_xml_entity(ent) {
                        out.push(ch);
                        i += rel + 2;
                        continue;
                    }
                }
            }
        }
        // Advance safely by one UTF-8 character boundary.
        let ch = src[i..].chars().next().unwrap_or('\u{FFFD}');
        out.push(ch);
        i += ch.len_utf8();
    }
}

pub fn decode_xml_attr(raw: &str) -> String {
    let mut out = String::with_capacity(raw.len());
    append_xml_decoded(raw, &mut out);
    out
}

fn decode_xml_entity(ent: &str) -> Option<char> {
    match ent {
        "lt" => Some('<'),
        "gt" => Some('>'),
        "amp" => Some('&'),
        "quot" => Some('"'),
        "apos" => Some('\''),
        "nbsp" => Some(' '),
        s if s.starts_with("#x") || s.starts_with("#X") => {
            u32::from_str_radix(&s[2..], 16).ok().and_then(char::from_u32)
        }
        s if s.starts_with('#') => s[1..].parse::<u32>().ok().and_then(char::from_u32),
        _ => None,
    }
}

fn is_block_newline_tag(tag: &str) -> bool {
    matches!(
        tag.to_ascii_lowercase().as_str(),
        "p" | "tr" | "row" | "br" | "cr" | "li" | "h1" | "h2" | "h3" | "h4" | "h5" | "h6"
            | "div" | "si" | "sp" | "txbody"
    )
}

fn is_cell_separator_tag(tag: &str) -> bool {
    matches!(tag.to_ascii_lowercase().as_str(), "tc" | "td" | "th" | "tab" | "c")
}

/// Strip XML tags into searchable plain text preserving block newlines and cell separators.
/// Skips `<style>...</style>` and `<script>...</script>` blocks (e.g. EPUB XHTML).
pub fn strip_xml_tags(xml: &str) -> String {
    let mut out = String::with_capacity(xml.len() / 2);
    let mut pos = 0usize;
    let mut skip_style_or_script: Option<&'static str> = None;
    while pos < xml.len() {
        let Some(rel) = xml[pos..].find('<') else {
            if skip_style_or_script.is_none() {
                append_xml_decoded(&xml[pos..], &mut out);
            }
            break;
        };
        if rel > 0 && skip_style_or_script.is_none() {
            append_xml_decoded(&xml[pos..pos + rel], &mut out);
        }
        let lt = pos + rel;
        if xml[lt..].starts_with("<!--") {
            pos = match xml[lt + 4..].find("-->") {
                Some(cc) => lt + 4 + cc + 3,
                None => xml.len(),
            };
            continue;
        }
        if xml[lt..].starts_with("<![CDATA[") {
            if let Some(cc) = xml[lt + 9..].find("]]>") {
                if skip_style_or_script.is_none() {
                    out.push_str(&xml[lt + 9..lt + 9 + cc]);
                }
                pos = lt + 9 + cc + 3;
                continue;
            }
            pos = xml.len();
            continue;
        }
        let Some(gt_rel) = xml[lt + 1..].find('>') else {
            break;
        };
        let gt = lt + 1 + gt_rel;
        let inner = xml[lt + 1..gt].trim();
        if let Some(stripped) = inner.strip_prefix('/') {
            let name = stripped.split(|c: char| c.is_ascii_whitespace() || c == '/').next().unwrap_or("");
            let local = name.rsplit(':').next().unwrap_or(name);
            if let Some(skip_tag) = skip_style_or_script {
                if local.eq_ignore_ascii_case(skip_tag) {
                    skip_style_or_script = None;
                }
            } else if is_block_newline_tag(local) {
                if !out.is_empty() && !out.ends_with('\n') {
                    out.push('\n');
                }
            } else if is_cell_separator_tag(local) {
                if !out.is_empty() && !out.ends_with(' ') && !out.ends_with('\n') && !out.ends_with('\t') {
                    out.push('\t');
                }
            }
        } else if !inner.starts_with('?') && !inner.starts_with('!') {
            let name = inner.split(|c: char| c.is_ascii_whitespace() || c == '/').next().unwrap_or("");
            let local = name.rsplit(':').next().unwrap_or(name);
            let self_closing = inner.ends_with('/');
            if skip_style_or_script.is_none() {
                if !self_closing && local.eq_ignore_ascii_case("style") {
                    skip_style_or_script = Some("style");
                } else if !self_closing && local.eq_ignore_ascii_case("script") {
                    skip_style_or_script = Some("script");
                } else if self_closing && is_block_newline_tag(local) {
                    if !out.is_empty() && !out.ends_with('\n') {
                        out.push('\n');
                    }
                } else if local.eq_ignore_ascii_case("tab") {
                    out.push('\t');
                }
            }
        }
        pos = gt + 1;
    }
    out
}

fn is_spreadsheet_ext(lower_ext: &str) -> bool {
    matches!(lower_ext, "xlsx" | "xlsm" | "xltx" | "xltm")
}

fn is_spreadsheet_shared_strings(lower_name: &str) -> bool {
    lower_name.ends_with("sharedstrings.xml")
}

fn is_spreadsheet_worksheet(lower_name: &str) -> bool {
    lower_name.starts_with("xl/worksheets/") && lower_name.ends_with(".xml")
}

fn is_zip_noise_entry(lower_name: &str) -> bool {
    lower_name.contains("styles.xml")
        || lower_name.contains("theme")
        || lower_name.contains("fonttable.xml")
        || lower_name.contains("numbering.xml")
        || lower_name.contains("settings.xml")
        || lower_name.contains("websettings.xml")
        || lower_name.contains("[content_types].xml")
        || lower_name.contains("_rels/")
        || lower_name.ends_with(".rels")
        || lower_name.contains("media/")
        || lower_name.contains("calcchain.xml")
}

fn is_matching_zip_entry(lower_name: &str, lower_ext: &str) -> bool {
    if is_zip_noise_entry(lower_name) {
        return false;
    }
    if is_spreadsheet_ext(lower_ext) {
        return is_spreadsheet_shared_strings(lower_name)
            || is_spreadsheet_worksheet(lower_name)
            || (lower_name.starts_with("xl/comments") && lower_name.ends_with(".xml"))
            || (lower_name.starts_with("xl/threadedcomments/") && lower_name.ends_with(".xml"))
            || (lower_name.starts_with("xl/charts/") && lower_name.ends_with(".xml"));
    }
    if matches!(lower_ext, "docx" | "docm" | "dotx" | "dotm") {
        return lower_name.starts_with("word/") && lower_name.ends_with(".xml");
    }
    if matches!(lower_ext, "pptx" | "pptm" | "potx" | "potm") {
        return (lower_name.starts_with("ppt/slides/") || lower_name.starts_with("ppt/notesslides/"))
            && lower_name.ends_with(".xml");
    }
    if matches!(lower_ext, "odt" | "ods" | "odp") {
        return lower_name == "content.xml" || lower_name == "meta.xml";
    }
    if lower_ext == "epub" {
        return lower_name.ends_with(".xhtml")
            || lower_name.ends_with(".html")
            || lower_name.ends_with(".htm")
            || lower_name.ends_with(".opf")
            || lower_name.ends_with(".ncx");
    }
    lower_name.ends_with(".xml")
        || lower_name.ends_with(".xhtml")
        || lower_name.ends_with(".html")
        || lower_name.ends_with(".htm")
        || lower_name.ends_with(".txt")
}

pub fn extract_spreadsheet_text_runs(inner: &str) -> String {
    let mut out = String::new();
    let mut pos = 0usize;
    while pos < inner.len() {
        let Some(rel) = inner[pos..].find('<') else {
            break;
        };
        let lt = pos + rel;
        let Some(tag) = parse_xml_tag(inner, lt) else {
            pos = lt + 1;
            continue;
        };
        if !tag.is_closing && tag.local_lower.eq_ignore_ascii_case("rph") && !tag.is_self_closing {
            let (_, after) = find_matching_close_tag(inner, tag.close_bracket + 1, "rph");
            pos = after;
            continue;
        }
        if !tag.is_closing && tag.local_lower.eq_ignore_ascii_case("t") && !tag.is_self_closing {
            let (close_lt, after) = find_matching_close_tag(inner, tag.close_bracket + 1, "t");
            append_xml_decoded(&inner[tag.close_bracket + 1..close_lt], &mut out);
            pos = after;
            continue;
        }
        pos = tag.close_bracket + 1;
    }
    out
}

pub fn parse_xlsx_shared_strings(xml: &str, mut is_cancelled: impl FnMut() -> bool) -> Vec<String> {
    let mut strings = Vec::new();
    let mut pos = 0usize;
    let mut iter = 0usize;
    while pos < xml.len() {
        iter = iter.wrapping_add(1);
        if (iter & 0x3FF) == 0 && is_cancelled() {
            return Vec::new();
        }
        let Some(rel) = xml[pos..].find('<') else {
            break;
        };
        let lt = pos + rel;
        let Some(tag) = parse_xml_tag(xml, lt) else {
            pos = lt + 1;
            continue;
        };
        if !tag.is_closing && tag.local_lower.eq_ignore_ascii_case("si") {
            if tag.is_self_closing {
                strings.push(String::new());
                pos = tag.close_bracket + 1;
            } else {
                let (close_lt, after) = find_matching_close_tag(xml, tag.close_bracket + 1, "si");
                strings.push(extract_spreadsheet_text_runs(&xml[tag.close_bracket + 1..close_lt]));
                pos = after;
            }
            continue;
        }
        pos = tag.close_bracket + 1;
    }
    strings
}

fn extract_xlsx_worksheet_text(
    xml: &str,
    shared_strings: &[String],
    referenced: &mut [bool],
    mut is_cancelled: impl FnMut() -> bool,
) -> String {
    let mut out = String::new();
    let mut pos = 0usize;
    let mut row_has_cell = false;
    let mut iter = 0usize;

    while pos < xml.len() {
        iter = iter.wrapping_add(1);
        if (iter & 0x3FF) == 0 && is_cancelled() {
            return String::new();
        }
        let Some(rel) = xml[pos..].find('<') else {
            break;
        };
        let lt = pos + rel;
        let Some(tag) = parse_xml_tag(xml, lt) else {
            pos = lt + 1;
            continue;
        };
        if tag.local_lower.eq_ignore_ascii_case("row") {
            if tag.is_closing {
                if row_has_cell && !out.ends_with('\n') {
                    out.push('\n');
                }
                row_has_cell = false;
            } else {
                row_has_cell = false;
            }
            pos = tag.close_bracket + 1;
            continue;
        }
        if !tag.is_closing && tag.local_lower.eq_ignore_ascii_case("c") && !tag.is_self_closing {
            let cell_type = get_xml_attr(xml, tag.attr_start, tag.close_bracket, "t").unwrap_or("");
            let (close_lt, after) = find_matching_close_tag(xml, tag.close_bracket + 1, "c");
            let inner = &xml[tag.close_bracket + 1..close_lt];

            let cell_text = if cell_type.eq_ignore_ascii_case("inlineStr") {
                extract_spreadsheet_text_runs(inner)
            } else {
                let mut val = String::new();
                let mut vp = 0usize;
                while vp < inner.len() {
                    let Some(vrel) = inner[vp..].find('<') else {
                        break;
                    };
                    let vlt = vp + vrel;
                    let Some(vtag) = parse_xml_tag(inner, vlt) else {
                        vp = vlt + 1;
                        continue;
                    };
                    if !vtag.is_closing && vtag.local_lower.eq_ignore_ascii_case("v") && !vtag.is_self_closing {
                        let (vcl, _) = find_matching_close_tag(inner, vtag.close_bracket + 1, "v");
                        append_xml_decoded(&inner[vtag.close_bracket + 1..vcl], &mut val);
                        break;
                    }
                    vp = vtag.close_bracket + 1;
                }
                if cell_type.eq_ignore_ascii_case("s") {
                    if let Ok(idx) = val.trim().parse::<usize>() {
                        if let Some(s) = shared_strings.get(idx) {
                            if let Some(r) = referenced.get_mut(idx) {
                                *r = true;
                            }
                            s.clone()
                        } else {
                            String::new()
                        }
                    } else {
                        String::new()
                    }
                } else {
                    val
                }
            };

            if !cell_text.is_empty() {
                if row_has_cell {
                    out.push('\t');
                }
                out.push_str(&cell_text);
                row_has_cell = true;
            }
            pos = after;
            continue;
        }
        pos = tag.close_bracket + 1;
    }

    if row_has_cell && !out.ends_with('\n') {
        out.push('\n');
    }
    out
}

fn append_block(out: &mut String, block: &str) -> bool {
    if block.is_empty() {
        return true;
    }
    if out.len().saturating_add(block.len()).saturating_add(1) > MAX_DOC_EXTRACTED_CHARS {
        let remain = MAX_DOC_EXTRACTED_CHARS.saturating_sub(out.len());
        if remain > 0 {
            let mut take = remain.min(block.len());
            while take > 0 && !block.is_char_boundary(take) {
                take -= 1;
            }
            out.push_str(&block[..take]);
        }
        return false;
    }
    out.push_str(block);
    if !out.ends_with('\n') {
        out.push('\n');
    }
    true
}

/// Unified pure-Rust OOXML / ODF / EPUB / ZIP text extractor replacing `ZipXmlExtractor.cpp`.
/// Uses Central Directory first, then falls back to sequential Local Header scanning for truncated ZIPs.
pub fn extract_zip_entries_text(
    zip_bytes: &[u8],
    extension: &str,
    mut is_cancelled: impl FnMut() -> bool,
) -> Option<String> {
    if zip_bytes.len() < 30 {
        return None;
    }
    let lower_ext = extension.trim_start_matches('.').to_ascii_lowercase();
    let is_sheet = is_spreadsheet_ext(&lower_ext);
    let mut out = String::new();
    let mut total_uncomp = 0usize;

    // 1. Primary path: Central Directory via unified `MemoryZip`
    if let Some(zip) = MemoryZip::open(zip_bytes, 65_536) {
        let matched: Vec<_> = zip
            .entries
            .iter()
            .filter(|e| !e.is_dir && is_matching_zip_entry(&e.lower_name, &lower_ext))
            .collect();

        if is_sheet {
            let mut shared_strings = Vec::new();
            for entry in &matched {
                if is_cancelled() {
                    return None;
                }
                if is_spreadsheet_shared_strings(&entry.lower_name) {
                    let budget = MAX_DOC_UNCOMPRESSED_TOTAL_BYTES.saturating_sub(total_uncomp).min(MAX_SINGLE_XML_UNCOMPRESSED_BYTES);
                    if let Some(raw) = zip.extract_entry_bounded(entry, budget) {
                        total_uncomp = total_uncomp.saturating_add(raw.len());
                        let xml = String::from_utf8_lossy(&raw);
                        shared_strings = parse_xlsx_shared_strings(&xml, &mut is_cancelled);
                    }
                    break;
                }
            }

            let mut referenced = vec![false; shared_strings.len()];
            for entry in &matched {
                if is_cancelled() {
                    return None;
                }
                if total_uncomp >= MAX_DOC_UNCOMPRESSED_TOTAL_BYTES || out.len() >= MAX_DOC_EXTRACTED_CHARS {
                    break;
                }
                if !is_spreadsheet_shared_strings(&entry.lower_name) && is_spreadsheet_worksheet(&entry.lower_name) {
                    let budget = MAX_DOC_UNCOMPRESSED_TOTAL_BYTES.saturating_sub(total_uncomp).min(MAX_SINGLE_XML_UNCOMPRESSED_BYTES);
                    if let Some(raw) = zip.extract_entry_bounded(entry, budget) {
                        total_uncomp = total_uncomp.saturating_add(raw.len());
                        let xml = String::from_utf8_lossy(&raw);
                        let sheet = extract_xlsx_worksheet_text(&xml, &shared_strings, &mut referenced, &mut is_cancelled);
                        if !append_block(&mut out, &sheet) {
                            break;
                        }
                    }
                }
            }

            for entry in &matched {
                if is_cancelled() {
                    return None;
                }
                if total_uncomp >= MAX_DOC_UNCOMPRESSED_TOTAL_BYTES || out.len() >= MAX_DOC_EXTRACTED_CHARS {
                    break;
                }
                if !is_spreadsheet_shared_strings(&entry.lower_name) && !is_spreadsheet_worksheet(&entry.lower_name) {
                    let budget = MAX_DOC_UNCOMPRESSED_TOTAL_BYTES.saturating_sub(total_uncomp).min(MAX_SINGLE_XML_UNCOMPRESSED_BYTES);
                    if let Some(raw) = zip.extract_entry_bounded(entry, budget) {
                        total_uncomp = total_uncomp.saturating_add(raw.len());
                        let xml = String::from_utf8_lossy(&raw);
                        if !append_block(&mut out, &strip_xml_tags(&xml)) {
                            break;
                        }
                    }
                }
            }

            for (idx, s) in shared_strings.iter().enumerate() {
                if !referenced.get(idx).copied().unwrap_or(false) && !s.is_empty() {
                    if !append_block(&mut out, s) {
                        break;
                    }
                }
            }
        } else {
            let mut seen_lower = HashSet::new();
            for entry in &matched {
                if is_cancelled() {
                    return None;
                }
                if total_uncomp >= MAX_DOC_UNCOMPRESSED_TOTAL_BYTES || out.len() >= MAX_DOC_EXTRACTED_CHARS {
                    break;
                }
                if !seen_lower.insert(entry.lower_name.as_str()) {
                    continue;
                }
                let budget = MAX_DOC_UNCOMPRESSED_TOTAL_BYTES.saturating_sub(total_uncomp).min(MAX_SINGLE_XML_UNCOMPRESSED_BYTES);
                if let Some(raw) = zip.extract_entry_bounded(entry, budget) {
                    total_uncomp = total_uncomp.saturating_add(raw.len());
                    let xml = String::from_utf8_lossy(&raw);
                    if !append_block(&mut out, &strip_xml_tags(&xml)) {
                        break;
                    }
                }
            }
        }

        if !out.is_empty() {
            return Some(out);
        }
    }

    // 2. Fallback: sequential Local Header scan for truncated / non-standard ZIPs
    let mut shared_strings = Vec::new();
    let mut deferred_sheets = Vec::new();
    let mut deferred_other = Vec::new();
    let mut cancelled = false;

    scan_local_headers_entries(zip_bytes, MAX_DOC_UNCOMPRESSED_TOTAL_BYTES, |lower_name, payload| {
        if is_cancelled() {
            cancelled = true;
            return false;
        }
        if !is_matching_zip_entry(lower_name, &lower_ext) {
            return true;
        }
        let xml = String::from_utf8_lossy(&payload).into_owned();
        if is_sheet {
            if is_spreadsheet_shared_strings(lower_name) {
                shared_strings = parse_xlsx_shared_strings(&xml, &mut is_cancelled);
            } else if is_spreadsheet_worksheet(lower_name) {
                deferred_sheets.push(xml);
            } else {
                deferred_other.push(xml);
            }
            true
        } else {
            append_block(&mut out, &strip_xml_tags(&xml))
        }
    });

    if cancelled {
        return None;
    }

    if is_sheet && (!shared_strings.is_empty() || !deferred_sheets.is_empty() || !deferred_other.is_empty()) {
        let mut referenced = vec![false; shared_strings.len()];
        for sheet_xml in &deferred_sheets {
            if is_cancelled() {
                return None;
            }
            let txt = extract_xlsx_worksheet_text(sheet_xml, &shared_strings, &mut referenced, &mut is_cancelled);
            if !append_block(&mut out, &txt) {
                break;
            }
        }
        for other_xml in &deferred_other {
            if !append_block(&mut out, &strip_xml_tags(other_xml)) {
                break;
            }
        }
        for (idx, s) in shared_strings.iter().enumerate() {
            if !referenced.get(idx).copied().unwrap_or(false) && !s.is_empty() {
                if !append_block(&mut out, s) {
                    break;
                }
            }
        }
    }

    (!out.is_empty()).then_some(out)
}
