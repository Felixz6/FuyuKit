#![deny(unsafe_code)]
//! Unified zero-dependency Rust pure algorithm kernel for FuyuKit (P1).
//!
//! All algorithm modules forbid `unsafe`; only `ffi` crosses the C ABI boundary.

pub mod gesture;
pub mod ocr_table;
pub mod pinyin;
pub mod pinyin_data;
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
}
