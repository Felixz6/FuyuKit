#![deny(unsafe_code)]
//! Unified zero-dependency Rust pure algorithm kernel for FuyuKit (P1).
//!
//! All algorithm modules forbid `unsafe`; only `ffi` crosses the C ABI boundary.

pub mod bookmark;
pub mod deep_ocr;
pub mod gesture;
pub mod ocr_layout;
pub mod ocr_table;
pub mod pinyin;
pub mod pinyin_data;
pub mod search_expr;
pub mod search_text;
pub mod text_expander;

#[allow(unsafe_code)]
pub mod ffi;

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn pinyin_basic_and_table_sorted() {
        assert_eq!(pinyin::lookup_syllable_bytes('微' as u16), Some(&b"wei"[..]));
        assert_eq!(pinyin::lookup_syllable_bytes('信' as u16), Some(&b"xin"[..]));
        assert_eq!(pinyin::lookup_syllable_bytes('A' as u16), None);
        let mut init = Vec::new();
        let mut full = Vec::new();
        let src: Vec<u16> = "微信App".encode_utf16().collect();
        pinyin::build_normalized_both(&src, &mut init, &mut full);
        assert_eq!(String::from_utf16_lossy(&init), "wxapp");
        assert_eq!(String::from_utf16_lossy(&full), "weixinapp");
    }

    #[test]
    fn text_expander_longest_match_fullwidth_and_macros() {
        let mut m = text_expander::TextExpanderMatcher::new();
        m.add_rule_utf8(0, b";d", text_expander::TriggerMode::Immediate, false, false);
        m.add_rule_utf8(1, b";date", text_expander::TriggerMode::Immediate, false, false);
        m.add_rule_utf8(2, b"brb", text_expander::TriggerMode::Delimiter, false, false);
        m.finalize_rules();

        for ch in "；ＤＡＴＥ".encode_utf16() {
            if let Some(hit) = m.push_char(ch) {
                // `;d` fires immediately on `Ｄ` (longest-match among already-typed chars)
                assert_eq!(hit.rule_index, 0);
                break;
            }
        }
        m.clear_buffer();
        // Delimiter word-boundary guard
        for ch in "abrb ".encode_utf16() {
            assert!(m.push_char(ch).is_none());
        }
        for ch in "BRB ".encode_utf16() {
            if let Some(hit) = m.push_char(ch) {
                assert_eq!(hit.rule_index, 2);
                assert_eq!(hit.erase_count, 4);
                assert_eq!(hit.delimiter_char, b' ' as u16);
                assert!(hit.triggered_by_delimiter);
            }
        }

        let dt = text_expander::LocalDateTime {
            year: 2026, month: 2, day: 28, hour: 9, minute: 5, second: 3, weekday: -1, unix_seconds: 0,
        };
        let repl: Vec<u16> = "{{date+1d}} {{weekday}} [{{cursor}}]{{clipboard}}".encode_utf16().collect();
        let clip: Vec<u16> = "{{date}}".encode_utf16().collect();
        let out = text_expander::expand_template_with_context(&repl, dt, &clip, &[], "zh-CN", 64, None);
        assert_eq!(String::from_utf16_lossy(&out.text), "2026-03-01 星期六 []{{date}}");
        assert_eq!(out.move_left_steps, 9);
    }

    #[test]
    fn search_text_boundary_words_and_dp() {
        let words = search_text::extract_boundary_words_lower("VisualStudioCode".as_bytes());
        assert_eq!(words, vec![b"visual".to_vec(), b"studio".to_vec(), b"code".to_vec()]);
        let refs: Vec<&[u8]> = words.iter().map(|w| w.as_slice()).collect();
        let m = search_text::match_word_boundary_prefix(&refs, b"vscode");
        assert_eq!(m.matched, 1);
        assert_eq!(m.covers_all_words, 1);
        assert_eq!(m.full_last_word, 1);

        let bl = search_text::extract_boundary_words_lower("哔哩哔哩".as_bytes());
        assert_eq!(bl, vec![b"b".to_vec(), b"l".to_vec(), b"b".to_vec(), b"l".to_vec()]);
    }

    #[test]
    fn ocr_table_grid_and_cf_html() {
        let tokens = vec![
            ocr_table::CellToken { text: "Name".into(), x: 10, y: 10, w: 60, h: 20 },
            ocr_table::CellToken { text: "Price".into(), x: 180, y: 10, w: 60, h: 20 },
            ocr_table::CellToken { text: "Apple".into(), x: 10, y: 50, w: 60, h: 20 },
            ocr_table::CellToken { text: "$1.50".into(), x: 180, y: 50, w: 60, h: 20 },
        ];
        let g = ocr_table::reconstruct_from_tokens(tokens);
        assert!(g.is_table);
        assert_eq!(g.row_count, 2);
        assert_eq!(g.col_count, 2);
        assert_eq!(g.cells[1][1], "$1.50");

        let html = ocr_table::escape_html("a<b&c\"d'e");
        assert_eq!(html, "a&lt;b&amp;c&quot;d&#39;e");
        let cf = ocr_table::build_cf_html_clipboard_payload("<b>hi</b>");
        assert!(cf.starts_with("Version:0.9\r\nStartHTML:"));
        assert!(cf.contains("<!--StartFragment--><b>hi</b><!--EndFragment-->"));
    }

    #[test]
    fn gesture_simplify_refine_shape_and_scribble() {
        let mut pts = Vec::new();
        for i in 0..=10 { pts.push(gesture::TrackPoint { x: 0, y: i * 12 }); }
        for i in 1..=10 { pts.push(gesture::TrackPoint { x: i * 12, y: 120 }); }
        let sim = gesture::compute_shape_similarity(&pts, "D-R");
        assert!(sim >= 85, "expected high similarity for D-R, got {}", sim);
        let refined = gesture::refine_code_with_path("D", &pts, 14, 1.0, 0);
        assert_eq!(refined, "D-R");
        let segs = vec![
            gesture::DirectionSegment { dir: gesture::DIR_DOWN, _pad: [0; 7], length: 1.0, dx: 0.0, dy: 0.0 },
            gesture::DirectionSegment { dir: gesture::DIR_DOWN_RIGHT, _pad: [0; 7], length: 1.0, dx: 0.0, dy: 0.0 },
        ];
        let simp = gesture::simplify_segments_detailed(segs, None, 1.0, 22.5, 0);
        assert_eq!(simp.len(), 2);
        assert_eq!(simp[0].dir, gesture::DIR_DOWN);
        assert_eq!(simp[1].dir, gesture::DIR_RIGHT);
        assert!(!gesture::is_scribble_canceled(&[gesture::DIR_DOWN, gesture::DIR_RIGHT], &pts, 1.0));
    }

    #[test]
    fn ocr_layout_seamless_join_and_paragraph_merge() {
        assert_eq!(ocr_layout::normalize_line_break_mode(b"smart_merge"), ocr_layout::LINE_BREAK_MODE_SMART_MERGE);
        assert_eq!(ocr_layout::normalize_line_break_mode(b"single_line"), ocr_layout::LINE_BREAK_MODE_SINGLE_LINE);
        assert_eq!(ocr_layout::normalize_line_break_mode(b"other"), ocr_layout::LINE_BREAK_MODE_PRESERVE);

        let r1 = ocr_layout::OcrRect { x: 100, y: 100, w: 150, h: 14 };
        let r2 = ocr_layout::OcrRect { x: 100, y: 116, w: 150, h: 14 };
        let r_right = ocr_layout::OcrRect { x: 600, y: 100, w: 150, h: 14 };
        assert!(ocr_layout::should_seamless_join_soft_wrapped_json_line(
            br#"{"ItemName":"KT154 "#,
            "电池组\"}".as_bytes(),
            Some(r1),
            Some(r2),
        ));
        assert!(!ocr_layout::should_seamless_join_soft_wrapped_json_line(
            br#"{"Name":"Alice"#,
            br#""Age": 30}"#,
            Some(r1),
            Some(r2),
        ));
        assert!(!ocr_layout::should_seamless_join_soft_wrapped_json_line(
            br#"{"Name":"Alice"#,
            br#"Smith"}"#,
            Some(r1),
            Some(r_right),
        ));
        assert!(ocr_layout::should_seamless_join_soft_wrapped_json_line(
            br#"C:\repo\Tools3000\build\"#,
            br#"bin\Release\FuyuKit.exe"#,
            Some(r1),
            Some(r2),
        ));
        assert!(!ocr_layout::should_seamless_join_soft_wrapped_json_line(
            br#"https://example.com/a/"#,
            br#"https://example.com/b"#,
            Some(r1),
            Some(r2),
        ));

        let raw: Vec<u16> = "This is an inter-\nnational standard.\n\n中文第一行\n第二行\n- Item 1\n- Item 2"
            .encode_utf16()
            .collect();
        let (merged, map) = ocr_layout::smart_merge_paragraphs_text_u16(&raw, true);
        let merged_s = String::from_utf16_lossy(&merged);
        assert_eq!(merged_s, "This is an international standard.\n\n中文第一行第二行\n- Item 1\n- Item 2");
        assert_eq!(map, vec![0, 0, -1, 1, 1, 2, 3]);

        let lines = vec![
            ocr_layout::OcrLayoutLine { text: b"Title", box_rect: ocr_layout::OcrRect { x: 100, y: 10, w: 80, h: 30 }, layout_region_id: 0 },
            ocr_layout::OcrLayoutLine { text: b"first line of body", box_rect: ocr_layout::OcrRect { x: 20, y: 60, w: 280, h: 16 }, layout_region_id: 0 },
            ocr_layout::OcrLayoutLine { text: b"second line wraps", box_rect: ocr_layout::OcrRect { x: 20, y: 80, w: 270, h: 16 }, layout_region_id: 0 },
        ];
        let (layout_merged, layout_map) = ocr_layout::smart_merge_paragraphs_with_layout_u16(&lines, &[], true);
        // dy=20 vs median_gap=4 triggers visual paragraph gap (\n\n)
        assert_eq!(String::from_utf16_lossy(&layout_merged), "Title\n\nfirst line of body second line wraps");
        assert_eq!(layout_map, vec![0, 1, 1]);

        let tight_heading = vec![
            ocr_layout::OcrLayoutLine { text: b"Title", box_rect: ocr_layout::OcrRect { x: 20, y: 24, w: 80, h: 30 }, layout_region_id: 0 },
            ocr_layout::OcrLayoutLine { text: b"first line of body", box_rect: ocr_layout::OcrRect { x: 20, y: 60, w: 280, h: 16 }, layout_region_id: 0 },
            ocr_layout::OcrLayoutLine { text: b"second line wraps", box_rect: ocr_layout::OcrRect { x: 20, y: 80, w: 270, h: 16 }, layout_region_id: 0 },
        ];
        let (tight_merged, tight_map) = ocr_layout::smart_merge_paragraphs_with_layout_u16(&tight_heading, &[], true);
        // Large heading with tight dy=6 breaks with single \n
        assert_eq!(String::from_utf16_lossy(&tight_merged), "Title\nfirst line of body second line wraps");
        assert_eq!(tight_map, vec![0, 1, 1]);

        let raw_align = b"first line\n\nsecond line";
        let align_refs: [&[u8]; 2] = [b"first line", b"second line"];
        let mut blanks = [0u8; 2];
        assert!(ocr_layout::align_raw_text_with_ocr_lines(raw_align, &align_refs, Some(&mut blanks)));
        assert_eq!(blanks, [0, 1]);
    }
}
