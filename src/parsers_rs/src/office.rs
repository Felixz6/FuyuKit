#![forbid(unsafe_code)]

//! Unified memory-safe Rust OOXML preview parsers (XLSX, DOCX, PPTX) built on `zip::MemoryZip`
//! and `xml::*`. Eliminates the duplicated C++ ZIP & XML parsers in `OfficeAndPdfPreview.cpp`.

use std::collections::{BTreeMap, HashMap, HashSet};

use crate::json::JsonBuf;
use crate::reader::{encode_base64_with_prefix, normalize_archive_path};
use crate::xml::{
    append_xml_decoded, decode_xml_attr, extract_spreadsheet_text_runs, find_matching_close_tag,
    get_xml_attr, parse_xlsx_shared_strings, parse_xml_tag,
};
use crate::zip::MemoryZip;

const MAX_XML_ENTRY_BYTES: usize = 32 * 1024 * 1024;

#[derive(Clone, Copy, PartialEq, Eq)]
enum NumFmtKind {
    General,
    Date,
    DateTime,
    Time,
    Percent,
    CurrencyOrDecimal,
}

struct StyleTable {
    kinds: Vec<NumFmtKind>,
    decimals: Vec<i32>,
}

fn classify_excel_num_fmt(num_fmt_id: u32, format_code: &str) -> (NumFmtKind, i32) {
    match num_fmt_id {
        14..=17 | 27..=31 | 36 | 50 | 57 | 58 => return (NumFmtKind::Date, -1),
        22 => return (NumFmtKind::DateTime, -1),
        18..=21 | 45..=47 => return (NumFmtKind::Time, -1),
        9 => return (NumFmtKind::Percent, 0),
        10 => return (NumFmtKind::Percent, 2),
        2 | 4 => return (NumFmtKind::CurrencyOrDecimal, 2),
        _ => {}
    }
    if format_code.is_empty() {
        return (NumFmtKind::General, -1);
    }
    let mut cleaned = String::with_capacity(format_code.len());
    let mut in_quotes = false;
    let mut in_brackets = false;
    let bytes = format_code.as_bytes();
    let mut i = 0;
    while i < bytes.len() {
        let ch = bytes[i];
        if ch == b'"' {
            in_quotes = !in_quotes;
            i += 1;
            continue;
        }
        if in_quotes {
            i += 1;
            continue;
        }
        if ch == b';' {
            break;
        }
        if ch == b'\\' && i + 1 < bytes.len() {
            i += 2;
            continue;
        }
        if ch == b'[' {
            in_brackets = true;
            i += 1;
            continue;
        }
        if ch == b']' {
            in_brackets = false;
            i += 1;
            continue;
        }
        if in_brackets {
            i += 1;
            continue;
        }
        cleaned.push((ch as char).to_ascii_lowercase());
        i += 1;
    }

    if cleaned.contains('%') {
        let dec = if let Some(dot) = cleaned.find('.') {
            cleaned[dot + 1..]
                .bytes()
                .take_while(|&b| b == b'0' || b == b'#')
                .count()
                .min(4) as i32
        } else {
            0
        };
        return (NumFmtKind::Percent, dec);
    }
    let has_y = cleaned.contains('y');
    let has_d = cleaned.contains('d');
    let has_h = cleaned.contains('h');
    let has_s = cleaned.contains('s');
    let has_m = cleaned.contains('m');
    if (has_y || has_d) && (has_h || has_s) {
        (NumFmtKind::DateTime, -1)
    } else if has_y || (has_m && has_d) {
        (NumFmtKind::Date, -1)
    } else if has_h && (has_m || has_s) {
        (NumFmtKind::Time, -1)
    } else {
        (NumFmtKind::General, -1)
    }
}

fn parse_styles_xml(xml: &str) -> StyleTable {
    let mut custom_fmts: HashMap<u32, String> = HashMap::new();
    let mut table = StyleTable {
        kinds: Vec::new(),
        decimals: Vec::new(),
    };
    let mut pos = 0usize;
    let mut in_cell_xfs = false;
    while pos < xml.len() {
        let Some(rel) = xml[pos..].find('<') else {
            break;
        };
        let lt = pos + rel;
        if xml[lt..].starts_with("<!--") {
            pos = xml[lt + 4..].find("-->").map_or(xml.len(), |c| lt + 4 + c + 3);
            continue;
        }
        let Some(tag) = parse_xml_tag(xml, lt) else {
            pos = lt + 1;
            continue;
        };
        if !tag.is_closing && tag.local_lower.eq_ignore_ascii_case("numfmt") {
            let id_s = get_xml_attr(xml, tag.attr_start, tag.close_bracket, "numfmtid")
                .map(decode_xml_attr)
                .unwrap_or_default();
            let code = get_xml_attr(xml, tag.attr_start, tag.close_bracket, "formatcode")
                .map(decode_xml_attr)
                .unwrap_or_default();
            if let Ok(id) = id_s.parse::<u32>() {
                if !code.is_empty() {
                    custom_fmts.insert(id, code);
                }
            }
        } else if tag.local_lower.eq_ignore_ascii_case("cellxfs") {
            if tag.is_closing {
                in_cell_xfs = false;
            } else if !tag.is_self_closing {
                in_cell_xfs = true;
            }
        } else if in_cell_xfs && !tag.is_closing && tag.local_lower.eq_ignore_ascii_case("xf") {
            let id = get_xml_attr(xml, tag.attr_start, tag.close_bracket, "numfmtid")
                .and_then(|s| decode_xml_attr(s).parse::<u32>().ok())
                .unwrap_or(0);
            let code = custom_fmts.get(&id).map_or("", String::as_str);
            let (kind, dec) = classify_excel_num_fmt(id, code);
            table.kinds.push(kind);
            table.decimals.push(dec);
        }
        pos = tag.close_bracket + 1;
    }
    table
}

fn format_excel_serial_date(serial: f64, kind: NumFmtKind) -> String {
    if !serial.is_finite() || serial < 0.0 || serial > 2_958_465.999_99 {
        return String::new();
    }
    if kind == NumFmtKind::Time {
        let frac = serial - serial.floor();
        let mut total_sec = (frac * 86_400.0).round() as i64 % 86_400;
        if total_sec < 0 {
            total_sec += 86_400;
        }
        return format!(
            "{:02}:{:02}:{:02}",
            total_sec / 3600,
            (total_sec % 3600) / 60,
            total_sec % 60
        );
    }
    let mut day_num = serial.floor() as i64;
    if day_num >= 60 {
        day_num -= 1;
    }
    let z = (day_num - 25_568) + 719_468;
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
    if kind == NumFmtKind::DateTime {
        let frac = serial - serial.floor();
        let mut total_sec = (frac * 86_400.0).round() as i64 % 86_400;
        if total_sec < 0 {
            total_sec += 86_400;
        }
        format!("{y:04}-{m:02}-{d:02} {:02}:{:02}", total_sec / 3600, (total_sec % 3600) / 60)
    } else {
        format!("{y:04}-{m:02}-{d:02}")
    }
}

fn format_numeric_value(v_raw: &str, style_idx: i32, styles: &StyleTable) -> String {
    if v_raw.is_empty() {
        return String::new();
    }
    if v_raw.len() >= 14 && v_raw.bytes().all(|b| b.is_ascii_digit()) {
        return v_raw.to_string();
    }
    let Ok(val) = v_raw.parse::<f64>() else {
        return v_raw.to_string();
    };
    if !val.is_finite() {
        return v_raw.to_string();
    }
    if style_idx >= 0 {
        if let Some(&kind) = styles.kinds.get(style_idx as usize) {
            let dec = styles.decimals.get(style_idx as usize).copied().unwrap_or(-1);
            match kind {
                NumFmtKind::Date | NumFmtKind::DateTime | NumFmtKind::Time => {
                    let s = format_excel_serial_date(val, kind);
                    if !s.is_empty() {
                        return s;
                    }
                }
                NumFmtKind::Percent => {
                    let prec = if dec >= 0 { dec as usize } else { 1 };
                    return format!("{:.prec$}%", val * 100.0, prec = prec);
                }
                NumFmtKind::CurrencyOrDecimal if dec >= 0 => {
                    let prec = dec as usize;
                    return format!("{val:.prec$}", prec = prec);
                }
                _ => {}
            }
        }
    }
    if v_raw.contains('.') && v_raw.len() >= 12 && val.abs() < 1e12 {
        let s = format!("{val:.6}");
        return s.trim_end_matches('0').trim_end_matches('.').to_string();
    }
    v_raw.to_string()
}

fn parse_excel_cell_col(ref_str: &str) -> Option<usize> {
    let mut col = 0usize;
    let mut any = false;
    for b in ref_str.bytes() {
        if b.is_ascii_alphabetic() {
            any = true;
            col = col.checked_mul(26)?.checked_add((b.to_ascii_uppercase() - b'A' + 1) as usize)?;
        } else {
            break;
        }
    }
    (any && col >= 1).then_some(col - 1)
}

fn parse_excel_cell_ref(ref_str: &str) -> Option<(usize, usize)> {
    let mut col = 0usize;
    let mut row = 0usize;
    let mut saw_col = false;
    let mut saw_row = false;
    for b in ref_str.bytes() {
        if b == b'$' {
            continue;
        }
        if b.is_ascii_alphabetic() && !saw_row {
            saw_col = true;
            col = col.checked_mul(26)?.checked_add((b.to_ascii_uppercase() - b'A' + 1) as usize)?;
        } else if b.is_ascii_digit() {
            saw_row = true;
            row = row.checked_mul(10)?.checked_add((b - b'0') as usize)?;
        } else {
            break;
        }
    }
    (saw_col && saw_row && col >= 1 && row >= 1).then_some((row - 1, col - 1))
}

fn find_sheet_rel_id(
    xml: &str,
    attr_start: usize,
    close_bracket: usize,
    rel_map: &HashMap<String, String>,
) -> String {
    if let Some(id) = get_xml_attr(xml, attr_start, close_bracket, "id") {
        let dec = decode_xml_attr(id);
        if rel_map.contains_key(&dec.to_ascii_lowercase()) {
            return dec;
        }
    }
    if let Some(slice) = xml.get(attr_start..close_bracket) {
        for cand in rel_map.keys() {
            if slice.to_ascii_lowercase().contains(&format!("\"{cand}\"")) {
                return cand.clone();
            }
        }
    }
    String::new()
}

fn decode_xlsx_cell(
    inner: &str,
    cell_type: &str,
    style_idx: i32,
    shared: &[String],
    styles: &StyleTable,
) -> String {
    if cell_type == "inlineStr" {
        return extract_spreadsheet_text_runs(inner);
    }
    let mut v_raw = String::new();
    let mut pos = 0usize;
    let mut in_v = false;
    let mut f_depth = 0usize;
    while pos < inner.len() {
        let Some(rel) = inner[pos..].find('<') else {
            if in_v && f_depth == 0 {
                append_xml_decoded(&inner[pos..], &mut v_raw);
            }
            break;
        };
        let lt = pos + rel;
        if in_v && f_depth == 0 && lt > pos {
            append_xml_decoded(&inner[pos..lt], &mut v_raw);
        }
        let Some(tag) = parse_xml_tag(inner, lt) else {
            pos = lt + 1;
            continue;
        };
        if tag.local_lower.eq_ignore_ascii_case("f") {
            if tag.is_closing {
                f_depth = f_depth.saturating_sub(1);
            } else if !tag.is_self_closing {
                f_depth += 1;
            }
        } else if tag.local_lower.eq_ignore_ascii_case("v") {
            if tag.is_closing {
                break;
            } else if !tag.is_self_closing {
                in_v = true;
            }
        }
        pos = tag.close_bracket + 1;
    }

    if cell_type == "s" {
        if let Ok(idx) = v_raw.trim().parse::<usize>() {
            return shared.get(idx).cloned().unwrap_or_default();
        }
        return String::new();
    }
    if cell_type == "b" {
        if v_raw == "1" {
            return "TRUE".to_string();
        }
        if v_raw == "0" {
            return "FALSE".to_string();
        }
    }
    if !v_raw.is_empty() {
        if cell_type.is_empty() || cell_type == "n" {
            return format_numeric_value(&v_raw, style_idx, styles);
        }
        return v_raw;
    }
    extract_spreadsheet_text_runs(inner)
}

fn media_mime_for_path(lower_path: &str) -> Option<&'static str> {
    if lower_path.ends_with(".png") {
        Some("image/png")
    } else if lower_path.ends_with(".jpg") || lower_path.ends_with(".jpeg") {
        Some("image/jpeg")
    } else if lower_path.ends_with(".gif") {
        Some("image/gif")
    } else if lower_path.ends_with(".webp") {
        Some("image/webp")
    } else if lower_path.ends_with(".bmp") {
        Some("image/bmp")
    } else if lower_path.ends_with(".svg") {
        Some("image/svg+xml")
    } else {
        None
    }
}

fn resolve_relative_zip_target(base_dir: &str, raw_target: &str) -> String {
    let mut target = normalize_archive_path(raw_target);
    if target.is_empty() {
        return String::new();
    }
    if target.starts_with("ppt/") || target.starts_with("word/") || target.starts_with("xl/") {
        return target;
    }
    let mut base = base_dir.to_string();
    while let Some(rest) = target.strip_prefix("../") {
        target = rest.to_string();
        if base.ends_with('/') {
            base.pop();
        }
        if let Some(slash) = base.rfind('/') {
            base.truncate(slash + 1);
        } else {
            base.clear();
        }
    }
    format!("{base}{target}")
}

fn extract_package_images(zip: &MemoryZip<'_>, prefix_lower: &str, max_images: usize) -> Vec<String> {
    let mut out = Vec::new();
    for entry in &zip.entries {
        if out.len() >= max_images {
            break;
        }
        if entry.is_dir || !entry.lower_name.starts_with(prefix_lower) {
            continue;
        }
        let Some(mime) = media_mime_for_path(&entry.lower_name) else {
            continue;
        };
        if let Some(bytes) = zip.extract_entry_bounded(entry, 4 * 1024 * 1024) {
            if !bytes.is_empty() {
                out.push(encode_base64_with_prefix(&format!("data:{mime};base64,"), &bytes));
            }
        }
    }
    out
}

/// Parse an `.xlsx` workbook buffer into `SpreadsheetPreviewResult` JSON.
pub fn extract_xlsx_preview_json(
    raw: &[u8],
    max_sheets: usize,
    max_rows: usize,
    max_cols: usize,
) -> Option<String> {
    let zip = MemoryZip::open(raw, 65_536)?;
    let max_cols = max_cols.max(1);

    let mut rel_by_id: HashMap<String, String> = HashMap::new();
    let mut custom_shared = String::new();
    if let Some(rels_xml) = zip.extract_text_bounded("xl/_rels/workbook.xml.rels", MAX_XML_ENTRY_BYTES) {
        let mut pos = 0usize;
        while pos < rels_xml.len() {
            let Some(rel) = rels_xml[pos..].find('<') else {
                break;
            };
            let lt = pos + rel;
            let Some(tag) = parse_xml_tag(&rels_xml, lt) else {
                pos = lt + 1;
                continue;
            };
            if !tag.is_closing && tag.local_lower.eq_ignore_ascii_case("relationship") {
                let id = get_xml_attr(&rels_xml, tag.attr_start, tag.close_bracket, "id")
                    .map(decode_xml_attr)
                    .unwrap_or_default();
                let rtype = get_xml_attr(&rels_xml, tag.attr_start, tag.close_bracket, "type")
                    .map(decode_xml_attr)
                    .unwrap_or_default()
                    .to_ascii_lowercase();
                let mut target = get_xml_attr(&rels_xml, tag.attr_start, tag.close_bracket, "target")
                    .map(decode_xml_attr)
                    .map(|s| normalize_archive_path(&s))
                    .unwrap_or_default();
                if !target.is_empty() && !target.starts_with("xl/") {
                    if let Some(rest) = target.strip_prefix("../") {
                        target = rest.to_string();
                    } else if !zip.has_entry(&target) {
                        target = format!("xl/{target}");
                    }
                }
                if rtype.contains("sharedstrings") && !target.is_empty() {
                    custom_shared = target.clone();
                }
                if !id.is_empty() && !target.is_empty() {
                    rel_by_id.insert(id.to_ascii_lowercase(), target);
                }
            }
            pos = tag.close_bracket + 1;
        }
    }

    let shared_strings = zip
        .extract_text_bounded("xl/sharedStrings.xml", MAX_XML_ENTRY_BYTES)
        .or_else(|| {
            if custom_shared.is_empty() {
                None
            } else {
                zip.extract_text_bounded(&custom_shared, MAX_XML_ENTRY_BYTES)
            }
        })
        .map(|xml| parse_xlsx_shared_strings(&xml, || false))
        .unwrap_or_default();

    let styles = zip
        .extract_text_bounded("xl/styles.xml", MAX_XML_ENTRY_BYTES)
        .map(|xml| parse_styles_xml(&xml))
        .unwrap_or(StyleTable {
            kinds: Vec::new(),
            decimals: Vec::new(),
        });

    let mut sheet_refs: Vec<(String, String)> = Vec::new();
    if let Some(wb_xml) = zip.extract_text_bounded("xl/workbook.xml", MAX_XML_ENTRY_BYTES) {
        let mut pos = 0usize;
        let mut fallback_idx = 1usize;
        while pos < wb_xml.len() {
            let Some(rel) = wb_xml[pos..].find('<') else {
                break;
            };
            let lt = pos + rel;
            let Some(tag) = parse_xml_tag(&wb_xml, lt) else {
                pos = lt + 1;
                continue;
            };
            if !tag.is_closing && tag.local_lower.eq_ignore_ascii_case("sheet") {
                let mut name = get_xml_attr(&wb_xml, tag.attr_start, tag.close_bracket, "name")
                    .map(decode_xml_attr)
                    .unwrap_or_default();
                let rid = find_sheet_rel_id(&wb_xml, tag.attr_start, tag.close_bracket, &rel_by_id);
                let target = rel_by_id
                    .get(&rid.to_ascii_lowercase())
                    .filter(|p| zip.has_entry(p))
                    .cloned()
                    .or_else(|| {
                        let cand = format!("xl/worksheets/sheet{fallback_idx}.xml");
                        zip.has_entry(&cand).then_some(cand)
                    });
                if name.is_empty() {
                    name = format!("Sheet{fallback_idx}");
                }
                if let Some(tp) = target {
                    sheet_refs.push((name, tp));
                }
                fallback_idx += 1;
            }
            pos = tag.close_bracket + 1;
        }
    }

    if sheet_refs.is_empty() {
        for i in 1..=24 {
            let cand = format!("xl/worksheets/sheet{i}.xml");
            if zip.has_entry(&cand) {
                sheet_refs.push((format!("Sheet{i}"), cand));
            }
        }
    }

    let total_sheet_count = sheet_refs.len();
    let truncated_sheets = total_sheet_count > max_sheets;
    let limit = total_sheet_count.min(max_sheets);

    let mut j = JsonBuf::with_capacity(4096);
    let mut emitted_sheets = 0usize;
    let mut sheets_json = JsonBuf::with_capacity(4096);

    for (name, path) in sheet_refs.into_iter().take(limit) {
        let Some(xml) = zip.extract_text_bounded(&path, MAX_XML_ENTRY_BYTES) else {
            continue;
        };
        let mut rows: Vec<Vec<String>> = Vec::new();
        let mut raw_merges: Vec<(usize, usize, usize, usize)> = Vec::new();
        let mut col_widths: HashMap<usize, f64> = HashMap::new();
        let mut row_map: HashMap<usize, usize> = HashMap::new();
        let mut max_obs_cols = 0usize;
        let mut auto_row = 0usize;
        let mut trunc_rows = false;
        let mut trunc_cols = false;

        let mut pos = 0usize;
        while pos < xml.len() {
            let Some(rel) = xml[pos..].find('<') else {
                break;
            };
            let lt = pos + rel;
            if xml[lt..].starts_with("<!--") {
                pos = xml[lt + 4..].find("-->").map_or(xml.len(), |c| lt + 4 + c + 3);
                continue;
            }
            let Some(tag) = parse_xml_tag(&xml, lt) else {
                pos = lt + 1;
                continue;
            };
            if !tag.is_closing && tag.local_lower.eq_ignore_ascii_case("col") {
                if let (Some(mn), Some(w)) = (
                    get_xml_attr(&xml, tag.attr_start, tag.close_bracket, "min")
                        .and_then(|s| decode_xml_attr(s).parse::<usize>().ok()),
                    get_xml_attr(&xml, tag.attr_start, tag.close_bracket, "width")
                        .and_then(|s| decode_xml_attr(s).parse::<f64>().ok()),
                ) {
                    let mx = get_xml_attr(&xml, tag.attr_start, tag.close_bracket, "max")
                        .and_then(|s| decode_xml_attr(s).parse::<usize>().ok())
                        .unwrap_or(mn);
                    if mn >= 1 && w > 0.5 && w < 256.0 {
                        for c in mn..=mx.min(max_cols) {
                            col_widths.insert(c - 1, w);
                        }
                    }
                }
                pos = tag.close_bracket + 1;
                continue;
            }
            if !tag.is_closing && tag.local_lower.eq_ignore_ascii_case("mergecell") {
                if let Some(ref_attr) = get_xml_attr(&xml, tag.attr_start, tag.close_bracket, "ref") {
                    if let Some((a, b)) = ref_attr.split_once(':') {
                        if let (Some((r1, c1)), Some((r2, c2))) =
                            (parse_excel_cell_ref(a), parse_excel_cell_ref(b))
                        {
                            if r2 >= r1 && c2 >= c1 && c1 < max_cols {
                                raw_merges.push((r1, c1, r2, c2.min(max_cols - 1)));
                            }
                        }
                    }
                }
                pos = tag.close_bracket + 1;
                continue;
            }
            if !tag.is_closing && tag.local_lower.eq_ignore_ascii_case("row") {
                let mut excel_row = auto_row;
                if let Some(r_attr) = get_xml_attr(&xml, tag.attr_start, tag.close_bracket, "r") {
                    if let Ok(parsed) = decode_xml_attr(r_attr).parse::<usize>() {
                        if parsed >= 1 {
                            excel_row = parsed - 1;
                        }
                    }
                }
                auto_row = excel_row + 1;
                if tag.is_self_closing {
                    pos = tag.close_bracket + 1;
                    continue;
                }
                if rows.len() >= max_rows {
                    trunc_rows = true;
                    let (_, after_sd) = find_matching_close_tag(&xml, tag.close_bracket + 1, "sheetdata");
                    pos = after_sd;
                    continue;
                }

                let mut row_cells: Vec<String> = Vec::new();
                let mut next_col = 0usize;
                let mut scan = tag.close_bracket + 1;
                while scan < xml.len() {
                    let Some(crel) = xml[scan..].find('<') else {
                        scan = xml.len();
                        break;
                    };
                    let clt = scan + crel;
                    let Some(itag) = parse_xml_tag(&xml, clt) else {
                        scan = clt + 1;
                        continue;
                    };
                    if itag.is_closing && itag.local_lower.eq_ignore_ascii_case("row") {
                        scan = itag.close_bracket + 1;
                        break;
                    }
                    if !itag.is_closing && itag.local_lower.eq_ignore_ascii_case("c") {
                        let col_idx = get_xml_attr(&xml, itag.attr_start, itag.close_bracket, "r")
                            .and_then(parse_excel_cell_col)
                            .unwrap_or(next_col);
                        next_col = col_idx + 1;
                        if itag.is_self_closing {
                            scan = itag.close_bracket + 1;
                            continue;
                        }
                        let ctype = get_xml_attr(&xml, itag.attr_start, itag.close_bracket, "t").unwrap_or("");
                        let sidx = get_xml_attr(&xml, itag.attr_start, itag.close_bracket, "s")
                            .and_then(|s| s.parse::<i32>().ok())
                            .unwrap_or(-1);
                        let (c_close, c_after) = find_matching_close_tag(&xml, itag.close_bracket + 1, "c");
                        if col_idx >= max_cols {
                            trunc_cols = true;
                        } else {
                            let val = decode_xlsx_cell(
                                &xml[itag.close_bracket + 1..c_close],
                                ctype,
                                sidx,
                                &shared_strings,
                                &styles,
                            );
                            if !val.is_empty() {
                                if row_cells.len() <= col_idx {
                                    row_cells.resize(col_idx + 1, String::new());
                                }
                                row_cells[col_idx] = val;
                            }
                        }
                        scan = c_after;
                        continue;
                    }
                    scan = itag.close_bracket + 1;
                }
                while row_cells.last().is_some_and(String::is_empty) {
                    row_cells.pop();
                }
                if !row_cells.is_empty() {
                    row_map.insert(excel_row, rows.len());
                    max_obs_cols = max_obs_cols.max(row_cells.len());
                    rows.push(row_cells);
                }
                pos = scan;
                continue;
            }
            pos = tag.close_bracket + 1;
        }

        let mut merges: Vec<(usize, usize, usize, usize)> = Vec::new();
        for (sr, sc, er, ec) in raw_merges {
            let Some(&msr) = row_map.get(&sr) else {
                continue;
            };
            let mut mer = msr;
            for rr in sr..=er {
                if let Some(&mapped) = row_map.get(&rr) {
                    mer = mer.max(mapped);
                }
            }
            let cec = ec.min(max_cols - 1);
            max_obs_cols = max_obs_cols.max(cec + 1);
            if mer > msr || cec > sc {
                merges.push((msr, sc, mer, cec));
            }
        }

        if max_obs_cols > 0 {
            for r in &mut rows {
                if r.len() < max_obs_cols {
                    r.resize(max_obs_cols, String::new());
                }
            }
        }

        if emitted_sheets > 0 {
            sheets_json.raw(",");
        }
        sheets_json.raw("{\"name\":");
        sheets_json.push_str_escaped(&name);
        sheets_json.raw(",\"truncatedRows\":");
        sheets_json.push_bool(trunc_rows);
        sheets_json.raw(",\"truncatedCols\":");
        sheets_json.push_bool(trunc_cols);
        sheets_json.raw(",\"rows\":[");
        for (ri, r) in rows.iter().enumerate() {
            if ri > 0 {
                sheets_json.raw(",");
            }
            sheets_json.raw("[");
            for (ci, c) in r.iter().enumerate() {
                if ci > 0 {
                    sheets_json.raw(",");
                }
                sheets_json.push_str_escaped(c);
            }
            sheets_json.raw("]");
        }
        sheets_json.raw("],\"merges\":[");
        for (mi, &(sr, sc, er, ec)) in merges.iter().enumerate() {
            if mi > 0 {
                sheets_json.raw(",");
            }
            sheets_json.raw("[");
            sheets_json.push_usize(sr);
            sheets_json.raw(",");
            sheets_json.push_usize(sc);
            sheets_json.raw(",");
            sheets_json.push_usize(er);
            sheets_json.raw(",");
            sheets_json.push_usize(ec);
            sheets_json.raw("]");
        }
        sheets_json.raw("],\"colWidths\":[");
        if max_obs_cols > 0 && !col_widths.is_empty() {
            for c in 0..max_obs_cols {
                if c > 0 {
                    sheets_json.raw(",");
                }
                sheets_json.push_f64(col_widths.get(&c).copied().unwrap_or(0.0));
            }
        }
        sheets_json.raw("]}");
        emitted_sheets += 1;
    }

    j.raw("{\"ok\":");
    j.push_bool(emitted_sheets > 0);
    j.raw(",\"truncatedSheets\":");
    j.push_bool(truncated_sheets);
    j.raw(",\"totalSheetCount\":");
    j.push_usize(total_sheet_count);
    j.raw(",\"sheets\":[");
    j.raw(&sheets_json.into_string());
    j.raw("]}");
    Some(j.into_string())
}

fn append_styled_word_run(run_text: &str, bold: bool, italic: bool, out: &mut String) {
    if run_text.is_empty() {
        return;
    }
    if (!bold && !italic) || run_text.trim().is_empty() {
        out.push_str(run_text);
        return;
    }
    let marker = if bold && italic {
        "***"
    } else if bold {
        "**"
    } else {
        "*"
    };
    let trimmed_start = run_text.len() - run_text.trim_start().len();
    let trimmed_end = run_text.trim_end().len();
    out.push_str(&run_text[..trimmed_start]);
    out.push_str(marker);
    out.push_str(&run_text[trimmed_start..trimmed_end]);
    out.push_str(marker);
    out.push_str(&run_text[trimmed_end..]);
}

fn extract_word_paragraph(
    p_inner: &str,
    emit_rich_md: bool,
    capture_images: bool,
) -> (i32, bool, String, Vec<String>) {
    let mut heading = 0i32;
    let mut is_list = false;
    let mut out = String::new();
    let mut image_rids = Vec::new();

    let mut pos = 0usize;
    let mut in_t = false;
    let mut in_run = false;
    let mut in_run_pr = false;
    let mut run_bold = false;
    let mut run_italic = false;
    let mut cur_run = String::new();
    let mut skip_depth = 0usize;
    let mut text_before_choice = 0usize;
    let mut choice_produced = false;

    let flush_run = |cur: &mut String, out: &mut String, b: bool, it: bool| {
        if !cur.is_empty() {
            append_styled_word_run(cur, emit_rich_md && b, emit_rich_md && it, out);
            cur.clear();
        }
    };

    while pos < p_inner.len() {
        let Some(rel) = p_inner[pos..].find('<') else {
            if in_t && skip_depth == 0 {
                let dst = if in_run && emit_rich_md { &mut cur_run } else { &mut out };
                append_xml_decoded(&p_inner[pos..], dst);
            }
            break;
        };
        let lt = pos + rel;
        if in_t && skip_depth == 0 && lt > pos {
            let dst = if in_run && emit_rich_md { &mut cur_run } else { &mut out };
            append_xml_decoded(&p_inner[pos..lt], dst);
        }
        let Some(tag) = parse_xml_tag(p_inner, lt) else {
            pos = lt + 1;
            continue;
        };
        if tag.local_lower.eq_ignore_ascii_case("choice") && skip_depth == 0 {
            if !tag.is_closing && !tag.is_self_closing {
                flush_run(&mut cur_run, &mut out, run_bold, run_italic);
                text_before_choice = out.len();
                choice_produced = false;
            } else if tag.is_closing {
                flush_run(&mut cur_run, &mut out, run_bold, run_italic);
                choice_produced = out.len() > text_before_choice;
            }
            pos = tag.close_bracket + 1;
            continue;
        }
        if tag.local_lower.eq_ignore_ascii_case("instrtext")
            || tag.local_lower.eq_ignore_ascii_case("deltext")
            || (tag.local_lower.eq_ignore_ascii_case("fallback") && choice_produced)
        {
            if tag.is_closing {
                skip_depth = skip_depth.saturating_sub(1);
                if tag.local_lower.eq_ignore_ascii_case("fallback") && skip_depth == 0 {
                    choice_produced = false;
                }
            } else if !tag.is_self_closing {
                skip_depth += 1;
            }
        } else if skip_depth == 0 {
            if tag.local_lower.eq_ignore_ascii_case("r") {
                if tag.is_closing {
                    flush_run(&mut cur_run, &mut out, run_bold, run_italic);
                    in_run = false;
                    in_run_pr = false;
                    run_bold = false;
                    run_italic = false;
                } else if !tag.is_self_closing {
                    flush_run(&mut cur_run, &mut out, run_bold, run_italic);
                    in_run = true;
                    in_run_pr = false;
                    run_bold = false;
                    run_italic = false;
                }
            } else if in_run && tag.local_lower.eq_ignore_ascii_case("rpr") {
                if tag.is_closing {
                    in_run_pr = false;
                } else if !tag.is_self_closing {
                    in_run_pr = true;
                }
            } else if in_run_pr && !tag.is_closing && tag.local_lower.eq_ignore_ascii_case("b") {
                let v = get_xml_attr(p_inner, tag.attr_start, tag.close_bracket, "val")
                    .map(decode_xml_attr)
                    .unwrap_or_default()
                    .to_ascii_lowercase();
                run_bold = v != "0" && v != "false";
            } else if in_run_pr && !tag.is_closing && tag.local_lower.eq_ignore_ascii_case("i") {
                let v = get_xml_attr(p_inner, tag.attr_start, tag.close_bracket, "val")
                    .map(decode_xml_attr)
                    .unwrap_or_default()
                    .to_ascii_lowercase();
                run_italic = v != "0" && v != "false";
            } else if !tag.is_closing && tag.local_lower.eq_ignore_ascii_case("pstyle") {
                let sv = get_xml_attr(p_inner, tag.attr_start, tag.close_bracket, "val")
                    .map(decode_xml_attr)
                    .unwrap_or_default()
                    .to_ascii_lowercase();
                if sv == "1" || sv.contains("heading1") || sv.contains("heading 1") {
                    heading = 1;
                } else if sv == "2" || sv.contains("heading2") || sv.contains("heading 2") {
                    heading = 2;
                } else if sv == "3" || sv.contains("heading3") || sv.contains("heading 3") {
                    heading = 3;
                }
            } else if !tag.is_closing && tag.local_lower.eq_ignore_ascii_case("numpr") {
                is_list = true;
            } else if !tag.is_closing && tag.local_lower.eq_ignore_ascii_case("blip") && capture_images {
                let rid = get_xml_attr(p_inner, tag.attr_start, tag.close_bracket, "embed")
                    .or_else(|| get_xml_attr(p_inner, tag.attr_start, tag.close_bracket, "link"))
                    .map(decode_xml_attr)
                    .unwrap_or_default();
                if !rid.is_empty() {
                    image_rids.push(rid);
                }
            } else if !tag.is_closing && tag.local_lower.eq_ignore_ascii_case("imagedata") && capture_images {
                let rid = get_xml_attr(p_inner, tag.attr_start, tag.close_bracket, "id")
                    .map(decode_xml_attr)
                    .unwrap_or_default();
                if !rid.is_empty() {
                    image_rids.push(rid);
                }
            } else if tag.local_lower.eq_ignore_ascii_case("t") {
                if tag.is_closing {
                    in_t = false;
                } else if !tag.is_self_closing {
                    in_t = true;
                }
            } else if !tag.is_closing && tag.local_lower.eq_ignore_ascii_case("tab") {
                if in_run && emit_rich_md {
                    cur_run.push('\t');
                } else {
                    out.push('\t');
                }
            } else if !tag.is_closing
                && (tag.local_lower.eq_ignore_ascii_case("br")
                    || tag.local_lower.eq_ignore_ascii_case("cr"))
            {
                flush_run(&mut cur_run, &mut out, run_bold, run_italic);
                out.push('\n');
            }
        }
        pos = tag.close_bracket + 1;
    }
    flush_run(&mut cur_run, &mut out, run_bold, run_italic);
    (heading, is_list, out, image_rids)
}

fn sanitize_md_cell(s: &str) -> String {
    s.replace('|', "\\|").replace(['\r', '\n'], " ")
}

fn parse_word_xml_to_md(
    xml: &str,
    max_chars: usize,
    image_idx_by_lower_rid: Option<&HashMap<String, usize>>,
) -> (String, bool, bool) {
    let mut out = String::new();
    let mut truncated = false;
    let mut emitted_inline_images = false;
    let mut pos = 0usize;

    while pos < xml.len() {
        if out.len() >= max_chars {
            truncated = true;
            break;
        }
        let Some(rel) = xml[pos..].find('<') else {
            break;
        };
        let lt = pos + rel;
        if xml[lt..].starts_with("<!--") {
            pos = xml[lt + 4..].find("-->").map_or(xml.len(), |c| lt + 4 + c + 3);
            continue;
        }
        let Some(tag) = parse_xml_tag(xml, lt) else {
            pos = lt + 1;
            continue;
        };
        if !tag.is_closing && tag.local_lower.eq_ignore_ascii_case("tbl") && !tag.is_self_closing {
            let (tbl_close, after_tbl) = find_matching_close_tag(xml, tag.close_bracket + 1, "tbl");
            let tbl_inner = &xml[tag.close_bracket + 1..tbl_close];
            let mut rows: Vec<Vec<String>> = Vec::new();
            let mut max_cols = 0usize;
            let mut tr_scan = 0usize;
            while tr_scan < tbl_inner.len() && rows.len() < 120 {
                let Some(trel) = tbl_inner[tr_scan..].find('<') else {
                    break;
                };
                let tr_lt = tr_scan + trel;
                let Some(tr_tag) = parse_xml_tag(tbl_inner, tr_lt) else {
                    tr_scan = tr_lt + 1;
                    continue;
                };
                if !tr_tag.is_closing && tr_tag.local_lower.eq_ignore_ascii_case("tr") && !tr_tag.is_self_closing {
                    let (tr_close, after_tr) = find_matching_close_tag(tbl_inner, tr_tag.close_bracket + 1, "tr");
                    let tr_inner = &tbl_inner[tr_tag.close_bracket + 1..tr_close];
                    let mut cells: Vec<String> = Vec::new();
                    let mut tc_scan = 0usize;
                    while tc_scan < tr_inner.len() && cells.len() < 24 {
                        let Some(crel) = tr_inner[tc_scan..].find('<') else {
                            break;
                        };
                        let tc_lt = tc_scan + crel;
                        let Some(tc_tag) = parse_xml_tag(tr_inner, tc_lt) else {
                            tc_scan = tc_lt + 1;
                            continue;
                        };
                        if !tc_tag.is_closing && tc_tag.local_lower.eq_ignore_ascii_case("tc") {
                            if tc_tag.is_self_closing {
                                cells.push(String::new());
                                tc_scan = tc_tag.close_bracket + 1;
                                continue;
                            }
                            let (tc_close, after_tc) = find_matching_close_tag(tr_inner, tc_tag.close_bracket + 1, "tc");
                            let tc_inner = &tr_inner[tc_tag.close_bracket + 1..tc_close];
                            let mut cell_acc = String::new();
                            let mut p_scan = 0usize;
                            while p_scan < tc_inner.len() {
                                let Some(prel) = tc_inner[p_scan..].find('<') else {
                                    break;
                                };
                                let p_lt = p_scan + prel;
                                let Some(p_tag) = parse_xml_tag(tc_inner, p_lt) else {
                                    p_scan = p_lt + 1;
                                    continue;
                                };
                                if !p_tag.is_closing && p_tag.local_lower.eq_ignore_ascii_case("p") && !p_tag.is_self_closing {
                                    let (p_close, after_p) = find_matching_close_tag(tc_inner, p_tag.close_bracket + 1, "p");
                                    let (_, _, pt, _) = extract_word_paragraph(&tc_inner[p_tag.close_bracket + 1..p_close], false, false);
                                    if !pt.is_empty() {
                                        if !cell_acc.is_empty() {
                                            cell_acc.push(' ');
                                        }
                                        cell_acc.push_str(&sanitize_md_cell(&pt));
                                    }
                                    p_scan = after_p;
                                    continue;
                                }
                                p_scan = p_tag.close_bracket + 1;
                            }
                            cells.push(cell_acc);
                            tc_scan = after_tc;
                            continue;
                        }
                        tc_scan = tc_tag.close_bracket + 1;
                    }
                    if !cells.is_empty() {
                        max_cols = max_cols.max(cells.len());
                        rows.push(cells);
                    }
                    tr_scan = after_tr;
                    continue;
                }
                tr_scan = tr_tag.close_bracket + 1;
            }
            if !rows.is_empty() && max_cols > 0 {
                if !out.is_empty() && !out.ends_with('\n') {
                    out.push('\n');
                }
                out.push('\n');
                for (ri, r) in rows.iter().enumerate() {
                    out.push_str("| ");
                    for ci in 0..max_cols {
                        if let Some(v) = r.get(ci) {
                            out.push_str(v);
                        }
                        out.push_str(" | ");
                    }
                    out.push('\n');
                    if ri == 0 {
                        out.push_str("| ");
                        for _ in 0..max_cols {
                            out.push_str("--- | ");
                        }
                        out.push('\n');
                    }
                    if out.len() >= max_chars {
                        truncated = true;
                        break;
                    }
                }
                out.push('\n');
            }
            pos = after_tbl;
            continue;
        }
        if !tag.is_closing && tag.local_lower.eq_ignore_ascii_case("p") && !tag.is_self_closing {
            let (p_close, after_p) = find_matching_close_tag(xml, tag.close_bracket + 1, "p");
            let (heading, is_list, mut pt, rids) = extract_word_paragraph(
                &xml[tag.close_bracket + 1..p_close],
                true,
                image_idx_by_lower_rid.is_some(),
            );
            while pt.ends_with([' ', '\t']) {
                pt.pop();
            }
            if !pt.is_empty() {
                match heading {
                    1 => out.push_str("# "),
                    2 => out.push_str("## "),
                    3 => out.push_str("### "),
                    _ if is_list => out.push_str("- "),
                    _ => {}
                }
                out.push_str(&pt);
                out.push_str("\n\n");
            }
            if let Some(map) = image_idx_by_lower_rid {
                for rid in rids {
                    if let Some(&idx) = map.get(&rid.to_ascii_lowercase()) {
                        out.push_str(&format!("![embedded](tools3000-embed://{idx})\n\n"));
                        emitted_inline_images = true;
                    }
                }
            }
            pos = after_p;
            continue;
        }
        pos = tag.close_bracket + 1;
    }
    (out, truncated, emitted_inline_images)
}

fn extract_drawing_paragraphs(xml: &str) -> Vec<String> {
    let mut lines = Vec::new();
    let mut pos = 0usize;
    while pos < xml.len() {
        let Some(rel) = xml[pos..].find('<') else {
            break;
        };
        let lt = pos + rel;
        let Some(tag) = parse_xml_tag(xml, lt) else {
            pos = lt + 1;
            continue;
        };
        if !tag.is_closing && tag.local_lower.eq_ignore_ascii_case("p") && !tag.is_self_closing {
            let (p_close, after_p) = find_matching_close_tag(xml, tag.close_bracket + 1, "p");
            let p_inner = &xml[tag.close_bracket + 1..p_close];
            let mut text = String::new();
            let mut pp = 0usize;
            let mut in_t = false;
            while pp < p_inner.len() {
                let Some(trel) = p_inner[pp..].find('<') else {
                    if in_t {
                        append_xml_decoded(&p_inner[pp..], &mut text);
                    }
                    break;
                };
                let tlt = pp + trel;
                if in_t && tlt > pp {
                    append_xml_decoded(&p_inner[pp..tlt], &mut text);
                }
                let Some(ttag) = parse_xml_tag(p_inner, tlt) else {
                    pp = tlt + 1;
                    continue;
                };
                if ttag.local_lower.eq_ignore_ascii_case("t") {
                    if ttag.is_closing {
                        in_t = false;
                    } else if !ttag.is_self_closing {
                        in_t = true;
                    }
                } else if !ttag.is_closing && ttag.local_lower.eq_ignore_ascii_case("br") {
                    text.push('\n');
                }
                pp = ttag.close_bracket + 1;
            }
            let trimmed = text.trim();
            if !trimmed.is_empty() {
                lines.push(trimmed.to_string());
            }
            pos = after_p;
            continue;
        }
        pos = tag.close_bracket + 1;
    }
    lines
}

/// Parse `.docx` / `.docm` / `.pptx` / `.pptm` / `.ppsx` into `DocumentPreviewResult` JSON.
pub fn extract_docx_or_pptx_markdown_json(
    raw: &[u8],
    lower_ext: &str,
    max_chars: usize,
) -> Option<String> {
    let zip = MemoryZip::open(raw, 65_536)?;
    let mut md = String::new();
    let mut truncated = false;
    let mut has_inline = false;
    let mut embedded_images: Vec<String> = Vec::new();
    let ok;

    if matches!(lower_ext, "docx" | "docm") {
        let mut main_doc = "word/document.xml".to_string();
        if !zip.has_entry(&main_doc) {
            if let Some(root_rels) = zip.extract_text_bounded("_rels/.rels", MAX_XML_ENTRY_BYTES) {
                let mut pos = 0usize;
                while pos < root_rels.len() {
                    let Some(rel) = root_rels[pos..].find('<') else {
                        break;
                    };
                    let lt = pos + rel;
                    let Some(tag) = parse_xml_tag(&root_rels, lt) else {
                        pos = lt + 1;
                        continue;
                    };
                    if !tag.is_closing && tag.local_lower.eq_ignore_ascii_case("relationship") {
                        let rtype = get_xml_attr(&root_rels, tag.attr_start, tag.close_bracket, "type")
                            .map(decode_xml_attr)
                            .unwrap_or_default()
                            .to_ascii_lowercase();
                        let target = get_xml_attr(&root_rels, tag.attr_start, tag.close_bracket, "target")
                            .map(|s| normalize_archive_path(&decode_xml_attr(s)))
                            .unwrap_or_default();
                        if rtype.contains("officedocument") && !target.is_empty() && zip.has_entry(&target) {
                            main_doc = target;
                            break;
                        }
                    }
                    pos = tag.close_bracket + 1;
                }
            }
        }

        let mut img_idx_map: HashMap<String, usize> = HashMap::new();
        if let Some(rels_xml) = zip.extract_text_bounded("word/_rels/document.xml.rels", MAX_XML_ENTRY_BYTES) {
            let mut pos = 0usize;
            while pos < rels_xml.len() && embedded_images.len() < 12 {
                let Some(rel) = rels_xml[pos..].find('<') else {
                    break;
                };
                let lt = pos + rel;
                let Some(tag) = parse_xml_tag(&rels_xml, lt) else {
                    pos = lt + 1;
                    continue;
                };
                if !tag.is_closing && tag.local_lower.eq_ignore_ascii_case("relationship") {
                    let rid = get_xml_attr(&rels_xml, tag.attr_start, tag.close_bracket, "id")
                        .map(decode_xml_attr)
                        .unwrap_or_default();
                    let rtype = get_xml_attr(&rels_xml, tag.attr_start, tag.close_bracket, "type")
                        .map(decode_xml_attr)
                        .unwrap_or_default()
                        .to_ascii_lowercase();
                    let mut target = get_xml_attr(&rels_xml, tag.attr_start, tag.close_bracket, "target")
                        .map(|s| normalize_archive_path(&decode_xml_attr(s)))
                        .unwrap_or_default();
                    if !rid.is_empty() && !target.is_empty() && rtype.contains("image") {
                        if !target.starts_with("word/") {
                            if let Some(rest) = target.strip_prefix("../") {
                                target = rest.to_string();
                            } else if !zip.has_entry(&target) {
                                target = format!("word/{target}");
                            }
                        }
                        let lower_t = target.to_ascii_lowercase();
                        if let Some(mime) = media_mime_for_path(&lower_t) {
                            if let Some(bytes) = zip.extract_by_name_bounded(&target, 6 * 1024 * 1024) {
                                if !bytes.is_empty() {
                                    img_idx_map.insert(rid.to_ascii_lowercase(), embedded_images.len());
                                    embedded_images.push(encode_base64_with_prefix(
                                        &format!("data:{mime};base64,"),
                                        &bytes,
                                    ));
                                }
                            }
                        }
                    }
                }
                pos = tag.close_bracket + 1;
            }
        }

        let Some(doc_xml) = zip.extract_text_bounded(&main_doc, MAX_XML_ENTRY_BYTES) else {
            return None;
        };
        let (parsed_md, trunc, inline) = parse_word_xml_to_md(
            &doc_xml,
            max_chars,
            (!img_idx_map.is_empty()).then_some(&img_idx_map),
        );
        md = parsed_md;
        truncated = trunc;
        has_inline = inline;

        if md.is_empty() {
            let mut extras: Vec<String> = zip
                .entries
                .iter()
                .filter(|e| {
                    (e.lower_name.starts_with("word/header")
                        || e.lower_name.starts_with("word/footer")
                        || e.lower_name == "word/footnotes.xml"
                        || e.lower_name == "word/endnotes.xml")
                        && e.lower_name.ends_with(".xml")
                })
                .map(|e| e.name.clone())
                .collect();
            extras.sort();
            for ep in extras {
                if md.len() >= max_chars {
                    break;
                }
                if let Some(xml) = zip.extract_text_bounded(&ep, MAX_XML_ENTRY_BYTES) {
                    let (part, _, _) = parse_word_xml_to_md(&xml, max_chars - md.len(), None);
                    md.push_str(&part);
                }
            }
        }
        if embedded_images.is_empty() {
            embedded_images = extract_package_images(&zip, "word/media/", 8);
        }
        ok = true;
    } else if matches!(lower_ext, "pptx" | "pptm" | "ppsx") {
        let mut slides: BTreeMap<u32, String> = BTreeMap::new();
        for e in &zip.entries {
            if let Some(rest) = e
                .lower_name
                .strip_prefix("ppt/slides/slide")
                .and_then(|s| s.strip_suffix(".xml"))
            {
                if let Ok(no) = rest.parse::<u32>() {
                    if no > 0 {
                        slides.insert(no, e.name.clone());
                    }
                }
            }
        }
        for (i, (slide_no, path)) in slides.iter().enumerate() {
            if i >= 30 || md.len() >= max_chars {
                truncated = true;
                break;
            }
            if let Some(xml) = zip.extract_text_bounded(path, MAX_XML_ENTRY_BYTES) {
                let lines = extract_drawing_paragraphs(&xml);
                if !lines.is_empty() {
                    md.push_str(&format!("## Slide {slide_no}\n\n"));
                    for (li, ln) in lines.iter().enumerate() {
                        if li == 0 {
                            md.push_str(&format!("**{ln}**\n\n"));
                        } else {
                            md.push_str(&format!("- {ln}\n"));
                        }
                    }
                    md.push('\n');
                }
            }
        }
        embedded_images = extract_package_images(&zip, "ppt/media/", 8);
        ok = !slides.is_empty() || zip.has_entry("ppt/presentation.xml");
    } else {
        return None;
    }

    let empty_doc = md.is_empty() && embedded_images.is_empty();
    let mut j = JsonBuf::with_capacity(md.len() + 512);
    j.raw("{\"ok\":");
    j.push_bool(ok);
    j.raw(",\"truncated\":");
    j.push_bool(truncated);
    j.raw(",\"emptyDocument\":");
    j.push_bool(empty_doc);
    j.raw(",\"hasInlineImageMarkers\":");
    j.push_bool(has_inline);
    j.raw(",\"markdownText\":");
    j.push_str_escaped(&md);
    j.raw(",\"embeddedImages\":[");
    for (idx, img) in embedded_images.iter().enumerate() {
        if idx > 0 {
            j.raw(",");
        }
        j.push_str_escaped(img);
    }
    j.raw("]}");
    Some(j.into_string())
}

/// Parse `.pptx` presentation into structured `PresentationPreviewResult` JSON.
pub fn extract_pptx_presentation_json(raw: &[u8], max_slides: usize) -> Option<String> {
    let zip = MemoryZip::open(raw, 65_536)?;
    let mut pres_rels: HashMap<String, String> = HashMap::new();
    if let Some(rels_xml) = zip.extract_text_bounded("ppt/_rels/presentation.xml.rels", MAX_XML_ENTRY_BYTES) {
        let mut pos = 0usize;
        while pos < rels_xml.len() {
            let Some(rel) = rels_xml[pos..].find('<') else {
                break;
            };
            let lt = pos + rel;
            let Some(tag) = parse_xml_tag(&rels_xml, lt) else {
                pos = lt + 1;
                continue;
            };
            if !tag.is_closing && tag.local_lower.eq_ignore_ascii_case("relationship") {
                let rid = get_xml_attr(&rels_xml, tag.attr_start, tag.close_bracket, "id")
                    .map(decode_xml_attr)
                    .unwrap_or_default();
                let target = get_xml_attr(&rels_xml, tag.attr_start, tag.close_bracket, "target")
                    .map(|s| resolve_relative_zip_target("ppt/", &decode_xml_attr(s)))
                    .unwrap_or_default();
                if !rid.is_empty() && !target.is_empty() {
                    pres_rels.insert(rid.to_ascii_lowercase(), target);
                }
            }
            pos = tag.close_bracket + 1;
        }
    }

    let mut aspect_ratio = 16.0f64 / 9.0;
    let mut ordered_slides: Vec<String> = Vec::new();
    if let Some(pres_xml) = zip.extract_text_bounded("ppt/presentation.xml", MAX_XML_ENTRY_BYTES) {
        let mut pos = 0usize;
        while pos < pres_xml.len() {
            let Some(rel) = pres_xml[pos..].find('<') else {
                break;
            };
            let lt = pos + rel;
            let Some(tag) = parse_xml_tag(&pres_xml, lt) else {
                pos = lt + 1;
                continue;
            };
            if !tag.is_closing && tag.local_lower.eq_ignore_ascii_case("sldsz") {
                if let (Some(cx), Some(cy)) = (
                    get_xml_attr(&pres_xml, tag.attr_start, tag.close_bracket, "cx")
                        .and_then(|s| decode_xml_attr(s).parse::<f64>().ok()),
                    get_xml_attr(&pres_xml, tag.attr_start, tag.close_bracket, "cy")
                        .and_then(|s| decode_xml_attr(s).parse::<f64>().ok()),
                ) {
                    if cx > 1000.0 && cy > 1000.0 {
                        aspect_ratio = (cx / cy).clamp(1.0, 2.5);
                    }
                }
            } else if !tag.is_closing && tag.local_lower.eq_ignore_ascii_case("sldid") {
                let rid = find_sheet_rel_id(&pres_xml, tag.attr_start, tag.close_bracket, &pres_rels);
                if let Some(path) = pres_rels.get(&rid.to_ascii_lowercase()) {
                    if zip.has_entry(path) {
                        ordered_slides.push(path.clone());
                    }
                }
            }
            pos = tag.close_bracket + 1;
        }
    }

    if ordered_slides.is_empty() {
        let mut by_num: BTreeMap<u32, String> = BTreeMap::new();
        for e in &zip.entries {
            if let Some(rest) = e
                .lower_name
                .strip_prefix("ppt/slides/slide")
                .and_then(|s| s.strip_suffix(".xml"))
            {
                if let Ok(no) = rest.parse::<u32>() {
                    if no > 0 {
                        by_num.insert(no, e.name.clone());
                    }
                }
            }
        }
        ordered_slides = by_num.into_values().collect();
    }

    if ordered_slides.is_empty() && !zip.has_entry("ppt/presentation.xml") {
        return None;
    }

    let total_slides = ordered_slides.len();
    let truncated = total_slides > max_slides;
    let mut total_images = 0usize;
    let mut any_visible = false;

    let mut slides_json = JsonBuf::with_capacity(4096);
    let mut emitted = 0usize;
    for (idx, slide_path) in ordered_slides.into_iter().take(max_slides).enumerate() {
        let Some(slide_xml) = zip.extract_text_bounded(&slide_path, MAX_XML_ENTRY_BYTES) else {
            continue;
        };
        let (dir, file) = match slide_path.rfind('/') {
            Some(s) => (&slide_path[..=s], &slide_path[s + 1..]),
            None => ("ppt/slides/", slide_path.as_str()),
        };
        let rels_path = format!("{dir}_rels/{file}.rels");
        let mut img_by_rid: HashMap<String, String> = HashMap::new();
        let mut notes_path = String::new();
        if let Some(rels_xml) = zip.extract_text_bounded(&rels_path, MAX_XML_ENTRY_BYTES) {
            let mut pos = 0usize;
            while pos < rels_xml.len() {
                let Some(rel) = rels_xml[pos..].find('<') else {
                    break;
                };
                let lt = pos + rel;
                let Some(tag) = parse_xml_tag(&rels_xml, lt) else {
                    pos = lt + 1;
                    continue;
                };
                if !tag.is_closing && tag.local_lower.eq_ignore_ascii_case("relationship") {
                    let rid = get_xml_attr(&rels_xml, tag.attr_start, tag.close_bracket, "id")
                        .map(decode_xml_attr)
                        .unwrap_or_default();
                    let rtype = get_xml_attr(&rels_xml, tag.attr_start, tag.close_bracket, "type")
                        .map(decode_xml_attr)
                        .unwrap_or_default()
                        .to_ascii_lowercase();
                    let resolved = get_xml_attr(&rels_xml, tag.attr_start, tag.close_bracket, "target")
                        .map(|s| resolve_relative_zip_target(dir, &decode_xml_attr(s)))
                        .unwrap_or_default();
                    if !rid.is_empty() && !resolved.is_empty() {
                        if rtype.contains("image") {
                            img_by_rid.insert(rid.to_ascii_lowercase(), resolved);
                        } else if rtype.contains("notesslide") && notes_path.is_empty() {
                            notes_path = resolved;
                        }
                    }
                }
                pos = tag.close_bracket + 1;
            }
        }

        let mut title = String::new();
        let mut body_blocks: Vec<String> = Vec::new();
        let mut tables: Vec<Vec<Vec<String>>> = Vec::new();
        let mut images: Vec<String> = Vec::new();
        let mut seen_rids: HashSet<String> = HashSet::new();

        let mut pos = 0usize;
        while pos < slide_xml.len() {
            let Some(rel) = slide_xml[pos..].find('<') else {
                break;
            };
            let lt = pos + rel;
            let Some(tag) = parse_xml_tag(&slide_xml, lt) else {
                pos = lt + 1;
                continue;
            };
            if !tag.is_closing && tag.local_lower.eq_ignore_ascii_case("sp") && !tag.is_self_closing {
                let (sp_close, after_sp) = find_matching_close_tag(&slide_xml, tag.close_bracket + 1, "sp");
                let sp_inner = &slide_xml[tag.close_bracket + 1..sp_close];
                let mut is_title = false;
                let mut is_footer = false;
                let mut sp_scan = 0usize;
                while sp_scan < sp_inner.len() {
                    let Some(phrel) = sp_inner[sp_scan..].find('<') else {
                        break;
                    };
                    let phlt = sp_scan + phrel;
                    let Some(phtag) = parse_xml_tag(sp_inner, phlt) else {
                        sp_scan = phlt + 1;
                        continue;
                    };
                    if !phtag.is_closing && phtag.local_lower.eq_ignore_ascii_case("ph") {
                        let pht = get_xml_attr(sp_inner, phtag.attr_start, phtag.close_bracket, "type")
                            .map(decode_xml_attr)
                            .unwrap_or_default()
                            .to_ascii_lowercase();
                        if pht == "title" || pht == "ctrtitle" {
                            is_title = true;
                        } else if matches!(pht.as_str(), "sldnum" | "dt" | "ftr") {
                            is_footer = true;
                        }
                        break;
                    }
                    sp_scan = phtag.close_bracket + 1;
                }
                if !is_footer {
                    for ln in extract_drawing_paragraphs(sp_inner) {
                        if is_title && title.is_empty() {
                            title = ln;
                        } else if body_blocks.len() < 40 {
                            body_blocks.push(ln);
                        }
                    }
                }
                pos = after_sp;
                continue;
            }
            if !tag.is_closing && tag.local_lower.eq_ignore_ascii_case("tbl") && !tag.is_self_closing && tables.len() < 4 {
                let (tbl_close, after_tbl) = find_matching_close_tag(&slide_xml, tag.close_bracket + 1, "tbl");
                let tbl_inner = &slide_xml[tag.close_bracket + 1..tbl_close];
                let mut tbl_rows: Vec<Vec<String>> = Vec::new();
                let mut tr_scan = 0usize;
                while tr_scan < tbl_inner.len() && tbl_rows.len() < 24 {
                    let Some(trel) = tbl_inner[tr_scan..].find('<') else {
                        break;
                    };
                    let tr_lt = tr_scan + trel;
                    let Some(tr_tag) = parse_xml_tag(tbl_inner, tr_lt) else {
                        tr_scan = tr_lt + 1;
                        continue;
                    };
                    if !tr_tag.is_closing && tr_tag.local_lower.eq_ignore_ascii_case("tr") && !tr_tag.is_self_closing {
                        let (tr_close, after_tr) = find_matching_close_tag(tbl_inner, tr_tag.close_bracket + 1, "tr");
                        let tr_inner = &tbl_inner[tr_tag.close_bracket + 1..tr_close];
                        let mut cells: Vec<String> = Vec::new();
                        let mut tc_scan = 0usize;
                        while tc_scan < tr_inner.len() && cells.len() < 12 {
                            let Some(crel) = tr_inner[tc_scan..].find('<') else {
                                break;
                            };
                            let tc_lt = tc_scan + crel;
                            let Some(tc_tag) = parse_xml_tag(tr_inner, tc_lt) else {
                                tc_scan = tc_lt + 1;
                                continue;
                            };
                            if !tc_tag.is_closing && tc_tag.local_lower.eq_ignore_ascii_case("tc") && !tc_tag.is_self_closing {
                                let (tc_close, after_tc) = find_matching_close_tag(tr_inner, tc_tag.close_bracket + 1, "tc");
                                let joined = extract_drawing_paragraphs(&tr_inner[tc_tag.close_bracket + 1..tc_close]).join(" ");
                                cells.push(joined);
                                tc_scan = after_tc;
                                continue;
                            }
                            tc_scan = tc_tag.close_bracket + 1;
                        }
                        if !cells.is_empty() {
                            tbl_rows.push(cells);
                        }
                        tr_scan = after_tr;
                        continue;
                    }
                    tr_scan = tr_tag.close_bracket + 1;
                }
                if !tbl_rows.is_empty() {
                    tables.push(tbl_rows);
                }
                pos = after_tbl;
                continue;
            }
            if !tag.is_closing && tag.local_lower.eq_ignore_ascii_case("blip") && images.len() < 4 && total_images < 24 {
                let rid = get_xml_attr(&slide_xml, tag.attr_start, tag.close_bracket, "embed")
                    .map(decode_xml_attr)
                    .unwrap_or_default()
                    .to_ascii_lowercase();
                if !rid.is_empty() && seen_rids.insert(rid.clone()) {
                    if let Some(ip) = img_by_rid.get(&rid) {
                        if let Some(mime) = media_mime_for_path(&ip.to_ascii_lowercase()) {
                            if let Some(bytes) = zip.extract_by_name_bounded(ip, 4 * 1024 * 1024) {
                                if !bytes.is_empty() {
                                    images.push(encode_base64_with_prefix(
                                        &format!("data:{mime};base64,"),
                                        &bytes,
                                    ));
                                    total_images += 1;
                                }
                            }
                        }
                    }
                }
            }
            pos = tag.close_bracket + 1;
        }

        if title.is_empty() && !body_blocks.is_empty() && body_blocks[0].len() <= 160 {
            title = body_blocks.remove(0);
        }

        let mut notes = String::new();
        if !notes_path.is_empty() {
            if let Some(nxml) = zip.extract_text_bounded(&notes_path, MAX_XML_ENTRY_BYTES) {
                for ln in extract_drawing_paragraphs(&nxml) {
                    if ln.len() <= 4 && ln.bytes().all(|b| b.is_ascii_digit()) {
                        continue;
                    }
                    if !notes.is_empty() {
                        notes.push('\n');
                    }
                    notes.push_str(&ln);
                }
            }
        }

        if !title.is_empty() || !body_blocks.is_empty() || !tables.is_empty() || !images.is_empty() {
            any_visible = true;
        }

        if emitted > 0 {
            slides_json.raw(",");
        }
        slides_json.raw("{\"slideNumber\":");
        slides_json.push_usize(idx + 1);
        slides_json.raw(",\"title\":");
        slides_json.push_str_escaped(&title);
        slides_json.raw(",\"bodyBlocks\":[");
        for (bi, b) in body_blocks.iter().enumerate() {
            if bi > 0 {
                slides_json.raw(",");
            }
            slides_json.push_str_escaped(b);
        }
        slides_json.raw("],\"tables\":[");
        for (ti, t) in tables.iter().enumerate() {
            if ti > 0 {
                slides_json.raw(",");
            }
            slides_json.raw("[");
            for (ri, r) in t.iter().enumerate() {
                if ri > 0 {
                    slides_json.raw(",");
                }
                slides_json.raw("[");
                for (ci, c) in r.iter().enumerate() {
                    if ci > 0 {
                        slides_json.raw(",");
                    }
                    slides_json.push_str_escaped(c);
                }
                slides_json.raw("]");
            }
            slides_json.raw("]");
        }
        slides_json.raw("],\"images\":[");
        for (ii, im) in images.iter().enumerate() {
            if ii > 0 {
                slides_json.raw(",");
            }
            slides_json.push_str_escaped(im);
        }
        slides_json.raw("],\"notes\":");
        slides_json.push_str_escaped(&notes);
        slides_json.raw("}");
        emitted += 1;
    }

    let mut j = JsonBuf::with_capacity(4096);
    j.raw("{\"ok\":true,\"truncated\":");
    j.push_bool(truncated);
    j.raw(",\"emptyPresentation\":");
    j.push_bool(!any_visible);
    j.raw(",\"slideAspectRatio\":");
    j.push_f64(aspect_ratio);
    j.raw(",\"totalSlideCount\":");
    j.push_usize(total_slides);
    j.raw(",\"slides\":[");
    j.raw(&slides_json.into_string());
    j.raw("]}");
    Some(j.into_string())
}
