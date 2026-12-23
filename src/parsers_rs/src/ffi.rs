//! C ABI boundary for `fuyukit_parsers_rs`.
//! This is the only module in the crate allowed to use `unsafe`.

use std::ffi::{CStr, CString};
use std::os::raw::c_char;
use std::ptr;
use std::slice;

use crate::design_cad;
use crate::font;
use crate::json::JsonBuf;
use crate::office;
use crate::pdf;
use crate::psd_dxf_text::{self, DxfTextLineState};
use crate::reader::{encode_base64_with_prefix, encode_rgba_to_png_bytes};
use crate::tar;
use crate::xml;
use crate::zip;

pub type FkpCancelFn = Option<extern "C" fn(ctx: *const std::ffi::c_void) -> u8>;
pub type FkpFallbackDecodeFn = Option<
    extern "C" fn(
        ctx: *const std::ffi::c_void,
        bytes_ptr: *const u8,
        bytes_len: usize,
        out_utf8_ptr: *mut u8,
        out_utf8_cap: usize,
    ) -> usize,
>;

#[repr(C)]
pub struct FkpZipEocdInfo {
    pub total_entries: u64,
    pub cd_size: u64,
    pub cd_offset: u64,
    pub zip64_eocd_offset: u64,
    pub has_zip64_locator: u8,
}

#[repr(C)]
pub struct FkpMeshMeta {
    pub ok: u8,
    pub truncated: u8,
    pub is_binary: u8,
    pub format_code: u8, // 0=unknown, 1=STL(Binary), 2=STL(ASCII), 3=Wavefront OBJ
    pub total_triangles: u32,
    pub sampled_triangles: u32,
    pub dim_x: f64,
    pub dim_y: f64,
    pub dim_z: f64,
}

const MAX_INPUT_LEN: usize = 512 * 1024 * 1024;

#[inline]
unsafe fn slice_from_raw<'a>(ptr: *const u8, len: usize) -> Option<&'a [u8]> {
    if ptr.is_null() || len == 0 || len > MAX_INPUT_LEN {
        return None;
    }
    Some(slice::from_raw_parts(ptr, len))
}

#[inline]
fn string_to_c(s: String) -> *mut c_char {
    // Replace interior NUL bytes so CString conversion never fails.
    let clean = if s.as_bytes().contains(&0) {
        s.replace('\0', "")
    } else {
        s
    };
    CString::new(clean).map_or(ptr::null_mut(), CString::into_raw)
}

#[inline]
unsafe fn cstr_to_lossy(ptr: *const c_char) -> String {
    if ptr.is_null() {
        return String::new();
    }
    CStr::from_ptr(ptr).to_string_lossy().into_owned()
}

#[inline]
unsafe fn make_cancel_cb(
    cancel_fn: FkpCancelFn,
    cancel_ctx: *const std::ffi::c_void,
) -> impl FnMut() -> bool {
    move || cancel_fn.is_some_and(|f| f(cancel_ctx) != 0)
}

#[no_mangle]
pub extern "C" fn fkp_free_string(ptr: *mut c_char) {
    if !ptr.is_null() {
        unsafe {
            drop(CString::from_raw(ptr));
        }
    }
}

#[no_mangle]
pub extern "C" fn fkp_free_bytes(ptr: *mut u8, len: usize) {
    if !ptr.is_null() && len > 0 {
        unsafe {
            drop(Box::from_raw(ptr::slice_from_raw_parts_mut(ptr, len)));
        }
    }
}

#[no_mangle]
pub extern "C" fn fkp_free_floats(ptr: *mut f32, len: usize) {
    if !ptr.is_null() && len > 0 {
        unsafe {
            drop(Box::from_raw(ptr::slice_from_raw_parts_mut(ptr, len)));
        }
    }
}

#[no_mangle]
pub extern "C" fn fkp_encode_rgba_to_png(
    rgba_ptr: *const u8,
    rgba_len: usize,
    width: u32,
    height: u32,
    out_ptr: *mut *mut u8,
    out_len: *mut usize,
) -> i32 {
    if out_ptr.is_null() || out_len.is_null() {
        return 0;
    }
    unsafe {
        *out_ptr = ptr::null_mut();
        *out_len = 0;
        let Some(rgba) = slice_from_raw(rgba_ptr, rgba_len) else {
            return 0;
        };
        let Some(png) = encode_rgba_to_png_bytes(rgba, width, height) else {
            return 0;
        };
        let mut boxed = png.into_boxed_slice();
        *out_len = boxed.len();
        *out_ptr = boxed.as_mut_ptr();
        std::mem::forget(boxed);
    }
    1
}

#[no_mangle]
pub extern "C" fn fkp_zip_find_eocd(
    tail_ptr: *const u8,
    tail_len: usize,
    file_size: u64,
    out_info: *mut FkpZipEocdInfo,
) -> i32 {
    if out_info.is_null() {
        return 0;
    }
    unsafe {
        let Some(tail) = slice_from_raw(tail_ptr, tail_len) else {
            return 0;
        };
        let Some(info) = zip::find_eocd_in_tail(tail, file_size) else {
            return 0;
        };
        *out_info = FkpZipEocdInfo {
            total_entries: info.total_entries,
            cd_size: info.cd_size,
            cd_offset: info.cd_offset,
            zip64_eocd_offset: info.zip64_eocd_offset,
            has_zip64_locator: if info.has_zip64_locator { 1 } else { 0 },
        };
    }
    1
}

#[no_mangle]
pub extern "C" fn fkp_zip_parse_zip64_eocd(
    z64_ptr: *const u8,
    z64_len: usize,
    out_total: *mut u64,
    out_cd_size: *mut u64,
    out_cd_off: *mut u64,
) -> i32 {
    if out_total.is_null() || out_cd_size.is_null() || out_cd_off.is_null() {
        return 0;
    }
    unsafe {
        let Some(z64) = slice_from_raw(z64_ptr, z64_len) else {
            return 0;
        };
        let Some((t, s, o)) = zip::parse_zip64_eocd(z64) else {
            return 0;
        };
        *out_total = t;
        *out_cd_size = s;
        *out_cd_off = o;
    }
    1
}

#[no_mangle]
pub extern "C" fn fkp_zip_inspect_cd_json(
    cd_ptr: *const u8,
    cd_len: usize,
    total_hint: u64,
    cd_truncated: u8,
    max_display: usize,
) -> *mut c_char {
    let Some(cd) = (unsafe { slice_from_raw(cd_ptr, cd_len) }) else {
        return ptr::null_mut();
    };
    string_to_c(zip::inspect_zip_cd_to_json(
        cd,
        total_hint,
        cd_truncated != 0,
        max_display,
    ))
}

#[no_mangle]
pub extern "C" fn fkp_tar_inspect_json(
    data_ptr: *const u8,
    data_len: usize,
    max_display: usize,
) -> *mut c_char {
    let Some(data) = (unsafe { slice_from_raw(data_ptr, data_len) }) else {
        return ptr::null_mut();
    };
    tar::inspect_tar_bytes(data, max_display).map_or(ptr::null_mut(), string_to_c)
}

#[no_mangle]
pub extern "C" fn fkp_targz_inspect_json(
    data_ptr: *const u8,
    data_len: usize,
    max_display: usize,
) -> *mut c_char {
    let Some(data) = (unsafe { slice_from_raw(data_ptr, data_len) }) else {
        return ptr::null_mut();
    };
    tar::inspect_tar_gz_bytes(data, max_display).map_or(ptr::null_mut(), string_to_c)
}

#[no_mangle]
pub extern "C" fn fkp_gz_inspect_standalone_json(
    data_ptr: *const u8,
    data_len: usize,
    fallback_name_utf8: *const c_char,
) -> *mut c_char {
    let Some(data) = (unsafe { slice_from_raw(data_ptr, data_len) }) else {
        return ptr::null_mut();
    };
    let fallback = unsafe { cstr_to_lossy(fallback_name_utf8) };
    tar::inspect_standalone_gz_bytes(data, &fallback).map_or(ptr::null_mut(), string_to_c)
}

#[no_mangle]
pub extern "C" fn fkp_font_inspect_json(data_ptr: *const u8, data_len: usize) -> *mut c_char {
    let Some(data) = (unsafe { slice_from_raw(data_ptr, data_len) }) else {
        return ptr::null_mut();
    };
    string_to_c(font::inspect_font_to_json(data))
}

#[no_mangle]
pub extern "C" fn fkp_font_extract_ttc_face(
    data_ptr: *const u8,
    data_len: usize,
    face_index: u32,
    out_ptr: *mut *mut u8,
    out_len: *mut usize,
) -> i32 {
    if out_ptr.is_null() || out_len.is_null() {
        return 0;
    }
    unsafe {
        *out_ptr = ptr::null_mut();
        *out_len = 0;
        let Some(data) = slice_from_raw(data_ptr, data_len) else {
            return 0;
        };
        let Some(ttf) = font::extract_standalone_ttf_from_ttc(data, face_index) else {
            return 0;
        };
        let mut boxed = ttf.into_boxed_slice();
        *out_len = boxed.len();
        *out_ptr = boxed.as_mut_ptr();
        std::mem::forget(boxed);
    }
    1
}

#[no_mangle]
pub extern "C" fn fkp_pdf_extract_text(
    data_ptr: *const u8,
    data_len: usize,
    cancel_fn: FkpCancelFn,
    cancel_ctx: *const std::ffi::c_void,
    decode_fn: FkpFallbackDecodeFn,
    decode_ctx: *const std::ffi::c_void,
) -> *mut c_char {
    let Some(data) = (unsafe { slice_from_raw(data_ptr, data_len) }) else {
        return ptr::null_mut();
    };
    let cancel_cb = unsafe { make_cancel_cb(cancel_fn, cancel_ctx) };
    let decode_cb = move |raw: &[u8]| -> Option<String> {
        let f = decode_fn?;
        let cap = raw.len().saturating_mul(4).max(64).min(65_536);
        let mut buf = vec![0u8; cap];
        let written = f(decode_ctx, raw.as_ptr(), raw.len(), buf.as_mut_ptr(), cap);
        if written == 0 || written > cap {
            return None;
        }
        String::from_utf8(buf[..written].to_vec()).ok()
    };
    pdf::extract_pdf_text(data, cancel_cb, decode_cb).map_or(ptr::null_mut(), string_to_c)
}

#[no_mangle]
pub extern "C" fn fkp_zip_xml_extract_text(
    data_ptr: *const u8,
    data_len: usize,
    ext_utf8: *const c_char,
    cancel_fn: FkpCancelFn,
    cancel_ctx: *const std::ffi::c_void,
) -> *mut c_char {
    let Some(data) = (unsafe { slice_from_raw(data_ptr, data_len) }) else {
        return ptr::null_mut();
    };
    let ext = unsafe { cstr_to_lossy(ext_utf8) };
    let cancel_cb = unsafe { make_cancel_cb(cancel_fn, cancel_ctx) };
    xml::extract_zip_entries_text(data, &ext, cancel_cb).map_or(ptr::null_mut(), string_to_c)
}

#[no_mangle]
pub extern "C" fn fkp_psd_ai_extract_text(
    data_ptr: *const u8,
    data_len: usize,
    cancel_fn: FkpCancelFn,
    cancel_ctx: *const std::ffi::c_void,
) -> *mut c_char {
    let Some(data) = (unsafe { slice_from_raw(data_ptr, data_len) }) else {
        return ptr::null_mut();
    };
    let cancel_cb = unsafe { make_cancel_cb(cancel_fn, cancel_ctx) };
    psd_dxf_text::extract_psd_ai_text(data, cancel_cb).map_or(ptr::null_mut(), string_to_c)
}

#[no_mangle]
pub extern "C" fn fkp_dxf_text_state_create() -> *mut DxfTextLineState {
    Box::into_raw(Box::new(DxfTextLineState::new()))
}

#[no_mangle]
pub extern "C" fn fkp_dxf_text_state_free(state: *mut DxfTextLineState) {
    if !state.is_null() {
        unsafe {
            drop(Box::from_raw(state));
        }
    }
}

#[no_mangle]
pub extern "C" fn fkp_dxf_text_state_feed(
    state: *mut DxfTextLineState,
    line_ptr: *const u8,
    line_len: usize,
    out_trimmed_len: *mut usize,
    out_line_number: *mut u32,
) -> u8 {
    if state.is_null() {
        return 0;
    }
    unsafe {
        let st = &mut *state;
        let line = if line_ptr.is_null() || line_len == 0 {
            &[]
        } else {
            slice::from_raw_parts(line_ptr, line_len.min(MAX_INPUT_LEN))
        };
        let line_no = st.line_number;
        if !out_line_number.is_null() {
            *out_line_number = line_no;
        }
        match st.feed_line(line) {
            Some(trimmed_len) => {
                if !out_trimmed_len.is_null() {
                    *out_trimmed_len = trimmed_len;
                }
                1
            }
            None => 0,
        }
    }
}

#[no_mangle]
pub extern "C" fn fkp_office_xlsx_preview_json(
    data_ptr: *const u8,
    data_len: usize,
    max_sheets: usize,
    max_rows: usize,
    max_cols: usize,
) -> *mut c_char {
    let Some(data) = (unsafe { slice_from_raw(data_ptr, data_len) }) else {
        return ptr::null_mut();
    };
    office::extract_xlsx_preview_json(data, max_sheets, max_rows, max_cols)
        .map_or(ptr::null_mut(), string_to_c)
}

#[no_mangle]
pub extern "C" fn fkp_office_docx_pptx_md_json(
    data_ptr: *const u8,
    data_len: usize,
    ext_utf8: *const c_char,
    max_chars: usize,
) -> *mut c_char {
    let Some(data) = (unsafe { slice_from_raw(data_ptr, data_len) }) else {
        return ptr::null_mut();
    };
    let ext = unsafe { cstr_to_lossy(ext_utf8) };
    office::extract_docx_or_pptx_markdown_json(data, &ext, max_chars)
        .map_or(ptr::null_mut(), string_to_c)
}

#[no_mangle]
pub extern "C" fn fkp_office_pptx_presentation_json(
    data_ptr: *const u8,
    data_len: usize,
    max_slides: usize,
) -> *mut c_char {
    let Some(data) = (unsafe { slice_from_raw(data_ptr, data_len) }) else {
        return ptr::null_mut();
    };
    office::extract_pptx_presentation_json(data, max_slides).map_or(ptr::null_mut(), string_to_c)
}

#[no_mangle]
pub extern "C" fn fkp_psd_preview_json(
    data_ptr: *const u8,
    data_len: usize,
    max_dim: u32,
    prefix_only: u8,
) -> *mut c_char {
    let Some(data) = (unsafe { slice_from_raw(data_ptr, data_len) }) else {
        return ptr::null_mut();
    };
    design_cad::extract_psd_preview_json(data, max_dim, prefix_only != 0)
        .map_or(ptr::null_mut(), string_to_c)
}

#[no_mangle]
pub extern "C" fn fkp_png_dimensions(
    data_ptr: *const u8,
    data_len: usize,
    out_w: *mut u32,
    out_h: *mut u32,
) -> i32 {
    if out_w.is_null() || out_h.is_null() {
        return 0;
    }
    unsafe {
        let Some(data) = slice_from_raw(data_ptr, data_len) else {
            return 0;
        };
        let Some((w, h)) = design_cad::parse_png_dimensions(data) else {
            return 0;
        };
        *out_w = w;
        *out_h = h;
    }
    1
}

#[no_mangle]
pub extern "C" fn fkp_png_scan_best(
    data_ptr: *const u8,
    data_len: usize,
    out_off: *mut usize,
    out_len: *mut usize,
    out_w: *mut u32,
    out_h: *mut u32,
) -> i32 {
    if out_off.is_null() || out_len.is_null() || out_w.is_null() || out_h.is_null() {
        return 0;
    }
    unsafe {
        let Some(data) = slice_from_raw(data_ptr, data_len) else {
            return 0;
        };
        let Some((off, len, w, h)) = design_cad::scan_best_embedded_png(data) else {
            return 0;
        };
        *out_off = off;
        *out_len = len;
        *out_w = w;
        *out_h = h;
    }
    1
}

#[no_mangle]
pub extern "C" fn fkp_dwg_parse_preview_dir_json(
    header_ptr: *const u8,
    header_len: usize,
    buf_ptr: *const u8,
    buf_len: usize,
    read_start: u64,
) -> *mut c_char {
    let Some(header) = (unsafe { slice_from_raw(header_ptr, header_len) }) else {
        return ptr::null_mut();
    };
    let Some(buf) = (unsafe { slice_from_raw(buf_ptr, buf_len) }) else {
        return ptr::null_mut();
    };
    let Some((label, entries)) = design_cad::parse_dwg_preview_directory(header, buf, read_start)
    else {
        return ptr::null_mut();
    };
    let mut j = JsonBuf::with_capacity(256 + entries.len() * 48);
    j.raw("{\"formatLabel\":");
    j.push_str_escaped(&label);
    j.raw(",\"entries\":[");
    for (idx, (code, off, sz)) in entries.iter().enumerate() {
        if idx > 0 {
            j.raw(",");
        }
        j.raw("{\"code\":");
        j.push_u32(*code as u32);
        j.raw(",\"offset\":");
        j.push_usize(*off);
        j.raw(",\"size\":");
        j.push_usize(*sz);
        j.raw("}");
    }
    j.raw("]}");
    string_to_c(j.into_string())
}

#[no_mangle]
pub extern "C" fn fkp_cdr_zip_extract_images_json(
    data_ptr: *const u8,
    data_len: usize,
) -> *mut c_char {
    let Some(data) = (unsafe { slice_from_raw(data_ptr, data_len) }) else {
        return ptr::null_mut();
    };
    let Some(pages) = design_cad::extract_cdr_zip_images(data) else {
        return ptr::null_mut();
    };
    let mut j = JsonBuf::with_capacity(4096);
    j.raw("{\"pages\":[");
    for (idx, (is_png, bytes)) in pages.iter().enumerate() {
        if idx > 0 {
            j.raw(",");
        }
        j.raw("{\"isPng\":");
        j.push_bool(*is_png);
        j.raw(",\"b64\":");
        j.push_str_escaped(&encode_base64_with_prefix("", bytes));
        j.raw("}");
    }
    j.raw("]}");
    string_to_c(j.into_string())
}

#[no_mangle]
pub extern "C" fn fkp_cdr_riff_find_disp(
    data_ptr: *const u8,
    data_len: usize,
    out_off: *mut usize,
    out_len: *mut usize,
) -> i32 {
    if out_off.is_null() || out_len.is_null() {
        return 0;
    }
    unsafe {
        let Some(data) = slice_from_raw(data_ptr, data_len) else {
            return 0;
        };
        let Some((off, len)) = design_cad::find_riff_disp_chunk(data) else {
            return 0;
        };
        *out_off = off;
        *out_len = len;
    }
    1
}

#[no_mangle]
pub extern "C" fn fkp_mesh_parse(
    data_ptr: *const u8,
    data_len: usize,
    ext_utf8: *const c_char,
    max_triangles: usize,
    out_meta: *mut FkpMeshMeta,
    out_pos: *mut *mut f32,
    out_pos_len: *mut usize,
) -> i32 {
    if out_meta.is_null() || out_pos.is_null() || out_pos_len.is_null() {
        return 0;
    }
    unsafe {
        *out_pos = ptr::null_mut();
        *out_pos_len = 0;
        let Some(data) = slice_from_raw(data_ptr, data_len) else {
            return 0;
        };
        let ext = cstr_to_lossy(ext_utf8);
        let Some(mesh) = design_cad::parse_3d_mesh(data, &ext, max_triangles) else {
            return 0;
        };
        let fmt_code = match mesh.format_label {
            "STL (Binary)" => 1,
            "STL (ASCII)" => 2,
            "Wavefront OBJ" => 3,
            _ => 0,
        };
        *out_meta = FkpMeshMeta {
            ok: if mesh.ok { 1 } else { 0 },
            truncated: if mesh.truncated { 1 } else { 0 },
            is_binary: if mesh.is_binary { 1 } else { 0 },
            format_code: fmt_code,
            total_triangles: mesh.total_triangles,
            sampled_triangles: mesh.sampled_triangles,
            dim_x: mesh.dimensions[0],
            dim_y: mesh.dimensions[1],
            dim_z: mesh.dimensions[2],
        };
        if !mesh.positions.is_empty() {
            let mut boxed = mesh.positions.into_boxed_slice();
            *out_pos_len = boxed.len();
            *out_pos = boxed.as_mut_ptr();
            std::mem::forget(boxed);
        }
    }
    1
}

#[no_mangle]
pub extern "C" fn fkp_dxf_clean_mtext(raw_utf8: *const c_char, len: usize) -> *mut c_char {
    let Some(bytes) = (unsafe { slice_from_raw(raw_utf8 as *const u8, len) }) else {
        return ptr::null_mut();
    };
    let s = String::from_utf8_lossy(bytes);
    string_to_c(design_cad::clean_dxf_mtext(&s))
}

#[no_mangle]
pub extern "C" fn fkp_dxf_aci_to_hex(aci: i32, out_adaptive: *mut u8) -> *mut c_char {
    let (hex, adaptive) = design_cad::aci_color_to_hex(aci);
    if !out_adaptive.is_null() {
        unsafe {
            *out_adaptive = if adaptive { 1 } else { 0 };
        }
    }
    string_to_c(hex)
}
