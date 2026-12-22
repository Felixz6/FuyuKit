// Copyright (c) 2026 Yy1 (yuan278501381) & FuyuKit contributors.
// All rights reserved. | GPL-3.0 License
//
// Unified memory-safe Rust parser kernel for FuyuKit (P0).
// Every parser module runs under `#![forbid(unsafe_code)]`; `unsafe` is strictly
// confined to `ffi.rs` at the C ABI boundary.

pub mod design_cad;
pub mod ffi;
pub mod font;
pub mod inflate;
pub mod json;
pub mod office;
pub mod pdf;
pub mod psd_dxf_text;
pub mod reader;
pub mod tar;
pub mod xml;
pub mod zip;

#[cfg(test)]
mod tests {
    use super::*;
    use miniz_oxide::deflate::{compress_to_vec, compress_to_vec_zlib};

    fn make_stored_zip(entries: &[(&str, &[u8], bool)]) -> Vec<u8> {
        let mut out = Vec::new();
        let mut cd = Vec::new();
        for &(name, body, deflate) in entries {
            let local_off = out.len() as u32;
            let (method, comp) = if deflate {
                (8u16, compress_to_vec(body, 1))
            } else {
                (0u16, body.to_vec())
            };
            let crc = reader::crc32(body);
            // Local file header
            out.extend_from_slice(&zip::ZIP_LOCAL_SIG.to_le_bytes());
            out.extend_from_slice(&20u16.to_le_bytes());
            out.extend_from_slice(&0x0800u16.to_le_bytes()); // UTF-8
            out.extend_from_slice(&method.to_le_bytes());
            out.extend_from_slice(&0u16.to_le_bytes());
            out.extend_from_slice(&0x5821u16.to_le_bytes()); // 2024-01-01
            out.extend_from_slice(&crc.to_le_bytes());
            out.extend_from_slice(&(comp.len() as u32).to_le_bytes());
            out.extend_from_slice(&(body.len() as u32).to_le_bytes());
            out.extend_from_slice(&(name.len() as u16).to_le_bytes());
            out.extend_from_slice(&0u16.to_le_bytes());
            out.extend_from_slice(name.as_bytes());
            out.extend_from_slice(&comp);

            // Central directory header
            cd.extend_from_slice(&zip::ZIP_CD_SIG.to_le_bytes());
            cd.extend_from_slice(&20u16.to_le_bytes());
            cd.extend_from_slice(&20u16.to_le_bytes());
            cd.extend_from_slice(&0x0800u16.to_le_bytes());
            cd.extend_from_slice(&method.to_le_bytes());
            cd.extend_from_slice(&0u16.to_le_bytes());
            cd.extend_from_slice(&0x5821u16.to_le_bytes());
            cd.extend_from_slice(&crc.to_le_bytes());
            cd.extend_from_slice(&(comp.len() as u32).to_le_bytes());
            cd.extend_from_slice(&(body.len() as u32).to_le_bytes());
            cd.extend_from_slice(&(name.len() as u16).to_le_bytes());
            cd.extend_from_slice(&0u16.to_le_bytes());
            cd.extend_from_slice(&0u16.to_le_bytes());
            cd.extend_from_slice(&0u16.to_le_bytes());
            cd.extend_from_slice(&0u16.to_le_bytes());
            cd.extend_from_slice(&0u32.to_le_bytes());
            cd.extend_from_slice(&local_off.to_le_bytes());
            cd.extend_from_slice(name.as_bytes());
        }
        let cd_off = out.len() as u32;
        let cd_sz = cd.len() as u32;
        out.extend_from_slice(&cd);
        out.extend_from_slice(&zip::ZIP_EOCD_SIG.to_le_bytes());
        out.extend_from_slice(&0u16.to_le_bytes());
        out.extend_from_slice(&0u16.to_le_bytes());
        out.extend_from_slice(&(entries.len() as u16).to_le_bytes());
        out.extend_from_slice(&(entries.len() as u16).to_le_bytes());
        out.extend_from_slice(&cd_sz.to_le_bytes());
        out.extend_from_slice(&cd_off.to_le_bytes());
        out.extend_from_slice(&0u16.to_le_bytes());
        out
    }

    #[test]
    fn zip_office_and_xml_roundtrip() {
        let wb = br#"<?xml version="1.0"?><workbook><sheets><sheet name="Budget" r:id="rId1"/></sheets></workbook>"#;
        let rels = br#"<?xml version="1.0"?><Relationships><Relationship Id="rId1" Target="worksheets/sheet1.xml"/></Relationships>"#;
        let sst = br#"<?xml version="1.0"?><sst><si><t>Item</t></si><si><t>Price</t></si></sst>"#;
        let sheet = br#"<?xml version="1.0"?><worksheet><sheetData><row r="1"><c r="A1" t="s"><v>0</v></c><c r="C1" t="s"><v>1</v></c></row></sheetData></worksheet>"#;
        let xlsx = make_stored_zip(&[
            ("xl/workbook.xml", wb, true),
            ("xl/_rels/workbook.xml.rels", rels, true),
            ("xl/sharedStrings.xml", sst, true),
            ("xl/worksheets/sheet1.xml", sheet, true),
        ]);

        let text = xml::extract_zip_entries_text(&xlsx, "xlsx", || false).unwrap();
        assert!(text.contains("Item"));
        assert!(text.contains("Price"));

        let preview = office::extract_xlsx_preview_json(&xlsx, 10, 100, 32).unwrap();
        assert!(preview.contains("\"ok\":true"));
        assert!(preview.contains("\"Budget\""));
        assert!(preview.contains("[\"Item\",\"\",\"Price\"]"));

        let arch = zip::find_eocd_in_tail(&xlsx, xlsx.len() as u64).unwrap();
        assert_eq!(arch.total_entries, 4);
    }

    #[test]
    fn pdf_flate_delimiters_and_inline_image() {
        let cs = b"BT /F1 12 Tf ) > ] { } [ [ (ignored_nested) ] (UPDATE ) -120 (OWOR) ] TJ BI /W 2 /H 2 /BPC 8 /CS /G ID )>]{}\r\nEI ( status_ok) Tj ET";
        let comp = compress_to_vec_zlib(cs, 1);
        let mut doc = format!("%PDF-1.7\n1 0 obj\n<< /Length {} /Filter /FlateDecode >>\nstream\r\n", comp.len()).into_bytes();
        doc.extend_from_slice(&comp);
        doc.extend_from_slice(b"\r\nendstream\nendobj\n%%EOF\n");

        let out = pdf::extract_pdf_text(&doc, || false, |_| None).unwrap();
        assert!(out.contains("UPDATE"));
        assert!(out.contains("OWOR"));
        assert!(out.contains("status_ok"));
        assert!(!out.contains("ignored_nested"));
    }

    #[test]
    fn pdf_tounicode_cmap_and_bomb_safety() {
        let cmap = b"beginbfchar\n<0001> <4E2D>\nendbfchar\nbeginbfrange\n<0010> <0011> <0041>\nendbfrange\n";
        let content = b"BT /F1 12 Tf <000100100011> Tj ET";
        let mut doc = Vec::new();
        doc.extend_from_slice(b"%PDF-1.7\n1 0 obj << /Type /Page /Resources << /Font << /F1 2 0 R >> >> /Contents 4 0 R >> endobj\n");
        doc.extend_from_slice(b"2 0 obj << /Type /Font /ToUnicode 3 0 R >> endobj\n");
        doc.extend_from_slice(format!("3 0 obj << /Length {} >> stream\n", cmap.len()).as_bytes());
        doc.extend_from_slice(cmap);
        doc.extend_from_slice(b"\nendstream endobj\n");
        doc.extend_from_slice(format!("4 0 obj << /Length {} >> stream\n", content.len()).as_bytes());
        doc.extend_from_slice(content);
        doc.extend_from_slice(b"\nendstream endobj\n");

        let out = pdf::extract_pdf_text(&doc, || false, |_| None).unwrap();
        assert!(out.contains("中AB"));
    }

    #[test]
    fn deflate_bomb_is_strictly_capped() {
        let huge = vec![b'A'; 512 * 1024];
        let comp = compress_to_vec(&huge, 6);
        let res = inflate::inflate_raw_bounded(&comp, 4096).unwrap();
        assert_eq!(res.data.len(), 4096);
        assert!(res.truncated);
    }

    #[test]
    fn tar_ustar_and_fuzz_malformed_inputs() {
        let mut tar_buf = vec![0u8; 1536];
        tar_buf[0..8].copy_from_slice(b"test.txt");
        tar_buf[124..135].copy_from_slice(b"00000000005");
        tar_buf[156] = b'0';
        tar_buf[512..517].copy_from_slice(b"hello");
        let j = tar::inspect_tar_bytes(&tar_buf, 100).unwrap();
        assert!(j.contains("\"test.txt\""));
        assert!(j.contains("\"totalFiles\":1"));

        // Truncated/corrupt buffers must never panic.
        for bad in [&[][..], &[0xFF; 3][..], b"8BPS\x00\x02\xFF\xFF", b"ttcf\x00\x01\x00\x00\xFF\xFF\xFF\xFF", b"PK\x05\x06"] {
            let _ = font::inspect_font_to_json(bad);
            let _ = font::extract_standalone_ttf_from_ttc(bad, 0);
            let _ = design_cad::extract_psd_preview_json(bad, 1024, false);
            let _ = design_cad::parse_3d_mesh(bad, "stl", 10);
            let _ = design_cad::parse_3d_mesh(bad, "obj", 10);
            let _ = pdf::extract_pdf_text(bad, || false, |_| None);
            let _ = xml::extract_zip_entries_text(bad, "docx", || false);
            let _ = tar::inspect_tar_bytes(bad, 10);
            let _ = tar::inspect_tar_gz_bytes(bad, 10);
            let _ = psd_dxf_text::extract_psd_ai_text(bad, || false);
        }
    }

    #[test]
    fn dxf_text_state_and_mesh_and_mtext() {
        let mut st = psd_dxf_text::DxfTextLineState::new();
        assert_eq!(st.feed_line(b"  1\r"), None);
        assert_eq!(st.feed_line(b"HELLO WORLD\r"), Some(11));
        assert_eq!(st.feed_line(b"10\r"), None);
        assert_eq!(st.feed_line(b"0.0\r"), None);

        assert_eq!(
            design_cad::clean_dxf_mtext("{\\fSimSun|b0;Wall\\P240mm}"),
            "Wall\n240mm"
        );
        let (hex, adaptive) = design_cad::aci_color_to_hex(4);
        assert_eq!(hex, "#06B6D4");
        assert!(!adaptive);

        let obj = b"v 0 0 0\nv 10 0 0\nv 10 20 0\nv 0 20 5\nf -4 -3 -2 -1\n";
        let m = design_cad::parse_3d_mesh(obj, "obj", 100).unwrap();
        assert!(m.ok);
        assert_eq!(m.total_triangles, 2);
        assert_eq!(m.dimensions, [10.0, 20.0, 5.0]);
    }

    #[test]
    fn xml_strip_skips_style_and_script_blocks() {
        let html = "<html><head><style>.Hidden { color: red; }</style><script>var secret = 1;</script></head><body><p>VisibleText</p></body></html>";
        let stripped = xml::strip_xml_tags(html);
        assert!(stripped.contains("VisibleText"));
        assert!(!stripped.contains("Hidden"));
        assert!(!stripped.contains("secret"));
    }
}
