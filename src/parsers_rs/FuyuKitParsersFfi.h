#pragma once
// Copyright (c) 2026 Yy1 (yuan278501381) & FuyuKit contributors.
// All rights reserved. | GPL-3.0 License
//
// C ABI declarations for the unified memory-safe Rust P0 parser kernel (`fuyukit_parsers_rs.lib`).

#include <cstddef>
#include <cstdint>

extern "C" {

using FkpCancelFn = uint8_t (*)(const void* ctx);
using FkpFallbackDecodeFn = size_t (*)(
    const void* ctx,
    const uint8_t* bytes_ptr,
    size_t bytes_len,
    uint8_t* out_utf8_ptr,
    size_t out_utf8_cap);

struct FkpZipEocdInfo {
    uint64_t total_entries;
    uint64_t cd_size;
    uint64_t cd_offset;
    uint64_t zip64_eocd_offset;
    uint8_t has_zip64_locator;
};

struct FkpMeshMeta {
    uint8_t ok;
    uint8_t truncated;
    uint8_t is_binary;
    uint8_t format_code; // 0=unknown, 1=STL (Binary), 2=STL (ASCII), 3=Wavefront OBJ
    uint32_t total_triangles;
    uint32_t sampled_triangles;
    double dim_x;
    double dim_y;
    double dim_z;
};

struct FkpDxfTextState;

void fkp_free_string(char* ptr);
void fkp_free_bytes(uint8_t* ptr, size_t len);
void fkp_free_floats(float* ptr, size_t len);

int32_t fkp_encode_rgba_to_png(
    const uint8_t* rgba_ptr,
    size_t rgba_len,
    uint32_t width,
    uint32_t height,
    uint8_t** out_ptr,
    size_t* out_len);

int32_t fkp_zip_find_eocd(
    const uint8_t* tail_ptr,
    size_t tail_len,
    uint64_t file_size,
    FkpZipEocdInfo* out_info);

int32_t fkp_zip_parse_zip64_eocd(
    const uint8_t* z64_ptr,
    size_t z64_len,
    uint64_t* out_total,
    uint64_t* out_cd_size,
    uint64_t* out_cd_off);

char* fkp_zip_inspect_cd_json(
    const uint8_t* cd_ptr,
    size_t cd_len,
    uint64_t total_hint,
    uint8_t cd_truncated,
    size_t max_display);

char* fkp_tar_inspect_json(const uint8_t* data_ptr, size_t data_len, size_t max_display);
char* fkp_targz_inspect_json(const uint8_t* data_ptr, size_t data_len, size_t max_display);
char* fkp_gz_inspect_standalone_json(const uint8_t* data_ptr, size_t data_len, const char* fallback_name_utf8);

char* fkp_font_inspect_json(const uint8_t* data_ptr, size_t data_len);
int32_t fkp_font_extract_ttc_face(
    const uint8_t* data_ptr,
    size_t data_len,
    uint32_t face_index,
    uint8_t** out_ptr,
    size_t* out_len);

char* fkp_pdf_extract_text(
    const uint8_t* data_ptr,
    size_t data_len,
    FkpCancelFn cancel_fn,
    const void* cancel_ctx,
    FkpFallbackDecodeFn decode_fn,
    const void* decode_ctx);

char* fkp_zip_xml_extract_text(
    const uint8_t* data_ptr,
    size_t data_len,
    const char* ext_utf8,
    FkpCancelFn cancel_fn,
    const void* cancel_ctx);

char* fkp_psd_ai_extract_text(
    const uint8_t* data_ptr,
    size_t data_len,
    FkpCancelFn cancel_fn,
    const void* cancel_ctx);

FkpDxfTextState* fkp_dxf_text_state_create();
void fkp_dxf_text_state_free(FkpDxfTextState* state);
uint8_t fkp_dxf_text_state_feed(
    FkpDxfTextState* state,
    const uint8_t* line_ptr,
    size_t line_len,
    size_t* out_trimmed_len,
    uint32_t* out_line_number);

char* fkp_office_xlsx_preview_json(
    const uint8_t* data_ptr,
    size_t data_len,
    size_t max_sheets,
    size_t max_rows,
    size_t max_cols);

char* fkp_office_docx_pptx_md_json(
    const uint8_t* data_ptr,
    size_t data_len,
    const char* ext_utf8,
    size_t max_chars);

char* fkp_office_pptx_presentation_json(
    const uint8_t* data_ptr,
    size_t data_len,
    size_t max_slides);

char* fkp_psd_preview_json(
    const uint8_t* data_ptr,
    size_t data_len,
    uint32_t max_dim,
    uint8_t prefix_only);

int32_t fkp_png_dimensions(const uint8_t* data_ptr, size_t data_len, uint32_t* out_w, uint32_t* out_h);
int32_t fkp_png_scan_best(
    const uint8_t* data_ptr,
    size_t data_len,
    size_t* out_off,
    size_t* out_len,
    uint32_t* out_w,
    uint32_t* out_h);

char* fkp_dwg_parse_preview_dir_json(
    const uint8_t* header_ptr,
    size_t header_len,
    const uint8_t* buf_ptr,
    size_t buf_len,
    uint64_t read_start);

char* fkp_cdr_zip_extract_images_json(const uint8_t* data_ptr, size_t data_len);
int32_t fkp_cdr_riff_find_disp(const uint8_t* data_ptr, size_t data_len, size_t* out_off, size_t* out_len);

int32_t fkp_mesh_parse(
    const uint8_t* data_ptr,
    size_t data_len,
    const char* ext_utf8,
    size_t max_triangles,
    FkpMeshMeta* out_meta,
    float** out_pos,
    size_t* out_pos_len);

char* fkp_dxf_clean_mtext(const char* raw_utf8, size_t len);
char* fkp_dxf_aci_to_hex(int32_t aci, uint8_t* out_adaptive);

} // extern "C"
