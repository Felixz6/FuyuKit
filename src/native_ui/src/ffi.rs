// ─────────────────────────────────────────────────────────────────────────────
// ffi.rs — Tools3000_NativeUi.dll C ABI 边界（100% catch_unwind 防崩溃隔离）
// ─────────────────────────────────────────────────────────────────────────────

use std::ffi::{c_char, c_void, CStr};
use std::panic::{catch_unwind, AssertUnwindSafe};
use std::path::PathBuf;

use crate::protocol::{
    AppearancePayload, LocksmithShowPayload, SearchResultsPayload, SearchShowPayload,
    SearchStatePayload, TranslateStatePayload, TrayShowPayload, TrayStatePayload,
};
use crate::runtime::{self, NativeActionCallbackFn};

fn cstr_to_str<'a>(ptr: *const c_char) -> &'a str {
    if ptr.is_null() {
        return "";
    }
    unsafe { CStr::from_ptr(ptr) }.to_str().unwrap_or("")
}

#[no_mangle]
pub extern "C" fn t3k_native_ui_init(
    app_dir_utf8: *const c_char,
    cb: Option<NativeActionCallbackFn>,
    user_data: *mut c_void,
) -> i32 {
    catch_unwind(AssertUnwindSafe(|| {
        let Some(func) = cb else { return 0 };
        let app_dir = PathBuf::from(cstr_to_str(app_dir_utf8));
        if runtime::init_runtime(app_dir, func, user_data as usize) {
            1
        } else {
            0
        }
    }))
    .unwrap_or(0)
}

#[no_mangle]
pub extern "C" fn t3k_native_ui_shutdown() {
    let _ = catch_unwind(AssertUnwindSafe(runtime::shutdown_runtime));
}

#[no_mangle]
pub extern "C" fn t3k_native_ui_set_appearance(appearance_json_utf8: *const c_char) {
    let _ = catch_unwind(AssertUnwindSafe(|| {
        let raw = cstr_to_str(appearance_json_utf8);
        if let Ok(ap) = serde_json::from_str::<AppearancePayload>(raw) {
            runtime::set_appearance(ap);
        }
    }));
}

// ── SearchWindow FFI ─────────────────────────────────────────────────────────

#[no_mangle]
pub extern "C" fn t3k_search_ui_show(show_json_utf8: *const c_char) -> i32 {
    catch_unwind(AssertUnwindSafe(|| {
        let raw = cstr_to_str(show_json_utf8);
        let payload: SearchShowPayload = serde_json::from_str(raw).unwrap_or_default();
        if runtime::search_show(payload) { 1 } else { 0 }
    }))
    .unwrap_or(0)
}

#[no_mangle]
pub extern "C" fn t3k_search_ui_hide() {
    let _ = catch_unwind(AssertUnwindSafe(runtime::search_hide));
}

#[no_mangle]
pub extern "C" fn t3k_search_ui_minimize() {
    let _ = catch_unwind(AssertUnwindSafe(runtime::search_minimize));
}

#[no_mangle]
pub extern "C" fn t3k_search_ui_set_maximized(maximized: i32) {
    let _ = catch_unwind(AssertUnwindSafe(|| {
        runtime::search_set_maximized(maximized != 0);
    }));
}

#[no_mangle]
pub extern "C" fn t3k_search_ui_set_pinned(pinned: i32) {
    let _ = catch_unwind(AssertUnwindSafe(|| {
        runtime::search_set_pinned(pinned != 0);
    }));
}

#[no_mangle]
pub extern "C" fn t3k_search_ui_set_results(results_json_utf8: *const c_char) {
    let _ = catch_unwind(AssertUnwindSafe(|| {
        let raw = cstr_to_str(results_json_utf8);
        if let Ok(res) = serde_json::from_str::<SearchResultsPayload>(raw) {
            runtime::search_set_results(res);
        }
    }));
}

#[no_mangle]
pub extern "C" fn t3k_search_ui_set_state(state_json_utf8: *const c_char) {
    let _ = catch_unwind(AssertUnwindSafe(|| {
        let raw = cstr_to_str(state_json_utf8);
        if let Ok(st) = serde_json::from_str::<SearchStatePayload>(raw) {
            runtime::search_set_state(st);
        }
    }));
}

#[no_mangle]
pub extern "C" fn t3k_search_ui_focus_input() {
    let _ = catch_unwind(AssertUnwindSafe(runtime::search_focus_input));
}

#[no_mangle]
pub extern "C" fn t3k_search_ui_show_toast(msg_utf8: *const c_char) {
    let _ = catch_unwind(AssertUnwindSafe(|| {
        runtime::search_show_toast(cstr_to_str(msg_utf8).to_string());
    }));
}

#[no_mangle]
pub extern "C" fn t3k_search_ui_get_hwnd() -> isize {
    catch_unwind(AssertUnwindSafe(runtime::search_get_hwnd)).unwrap_or(0)
}

#[no_mangle]
pub extern "C" fn t3k_search_ui_is_visible() -> i32 {
    catch_unwind(AssertUnwindSafe(|| if runtime::search_is_visible() { 1 } else { 0 })).unwrap_or(0)
}

#[no_mangle]
pub extern "C" fn t3k_search_ui_is_minimized() -> i32 {
    catch_unwind(AssertUnwindSafe(|| if runtime::search_is_minimized() { 1 } else { 0 }))
        .unwrap_or(0)
}

#[no_mangle]
pub extern "C" fn t3k_search_ui_is_foreground() -> i32 {
    catch_unwind(AssertUnwindSafe(|| if runtime::search_is_foreground() { 1 } else { 0 }))
        .unwrap_or(0)
}

#[no_mangle]
pub extern "C" fn t3k_search_ui_is_maximized() -> i32 {
    catch_unwind(AssertUnwindSafe(|| if runtime::search_is_maximized() { 1 } else { 0 }))
        .unwrap_or(0)
}

#[no_mangle]
pub extern "C" fn t3k_search_ui_is_pinned() -> i32 {
    catch_unwind(AssertUnwindSafe(|| if runtime::search_is_pinned() { 1 } else { 0 })).unwrap_or(0)
}

#[no_mangle]
pub extern "C" fn t3k_search_ui_get_rect(
    out_x: *mut i32,
    out_y: *mut i32,
    out_w: *mut i32,
    out_h: *mut i32,
) -> i32 {
    catch_unwind(AssertUnwindSafe(|| {
        if let Some((x, y, w, h)) = runtime::search_get_window_rect() {
            unsafe {
                if !out_x.is_null() { *out_x = x; }
                if !out_y.is_null() { *out_y = y; }
                if !out_w.is_null() { *out_w = w; }
                if !out_h.is_null() { *out_h = h; }
            }
            1
        } else {
            0
        }
    }))
    .unwrap_or(0)
}

// ── TrayWindow FFI ───────────────────────────────────────────────────────────

#[no_mangle]
pub extern "C" fn t3k_tray_ui_show(show_json_utf8: *const c_char) -> i32 {
    catch_unwind(AssertUnwindSafe(|| {
        let raw = cstr_to_str(show_json_utf8);
        let payload: TrayShowPayload = serde_json::from_str(raw).unwrap_or_default();
        if runtime::tray_show(payload) { 1 } else { 0 }
    }))
    .unwrap_or(0)
}

#[no_mangle]
pub extern "C" fn t3k_tray_ui_hide() {
    let _ = catch_unwind(AssertUnwindSafe(runtime::tray_hide));
}

#[no_mangle]
pub extern "C" fn t3k_tray_ui_set_state(state_json_utf8: *const c_char) {
    let _ = catch_unwind(AssertUnwindSafe(|| {
        let raw = cstr_to_str(state_json_utf8);
        if let Ok(st) = serde_json::from_str::<TrayStatePayload>(raw) {
            runtime::tray_set_state(st);
        }
    }));
}

#[no_mangle]
pub extern "C" fn t3k_tray_ui_get_hwnd() -> isize {
    catch_unwind(AssertUnwindSafe(runtime::tray_get_hwnd)).unwrap_or(0)
}

#[no_mangle]
pub extern "C" fn t3k_tray_ui_is_visible() -> i32 {
    catch_unwind(AssertUnwindSafe(|| if runtime::tray_is_visible() { 1 } else { 0 })).unwrap_or(0)
}

// ── QuickTranslate FFI ───────────────────────────────────────────────────────

#[no_mangle]
pub extern "C" fn t3k_translate_ui_present(state_json_utf8: *const c_char) -> i32 {
    catch_unwind(AssertUnwindSafe(|| {
        let raw = cstr_to_str(state_json_utf8);
        if let Ok(st) = serde_json::from_str::<TranslateStatePayload>(raw) {
            if runtime::translate_present(st) { 1 } else { 0 }
        } else {
            0
        }
    }))
    .unwrap_or(0)
}

#[no_mangle]
pub extern "C" fn t3k_translate_ui_hide() {
    let _ = catch_unwind(AssertUnwindSafe(runtime::translate_hide));
}

#[no_mangle]
pub extern "C" fn t3k_translate_ui_get_hwnd() -> isize {
    catch_unwind(AssertUnwindSafe(runtime::translate_get_hwnd)).unwrap_or(0)
}

#[no_mangle]
pub extern "C" fn t3k_translate_ui_is_visible() -> i32 {
    catch_unwind(AssertUnwindSafe(|| if runtime::translate_is_visible() { 1 } else { 0 }))
        .unwrap_or(0)
}

// ── FileLocksmith FFI（独立进程阻塞运行） ────────────────────────────────────

#[no_mangle]
pub extern "C" fn t3k_locksmith_ui_run_blocking(
    app_dir_utf8: *const c_char,
    show_json_utf8: *const c_char,
    appearance_json_utf8: *const c_char,
) -> i32 {
    catch_unwind(AssertUnwindSafe(|| {
        let app_dir = PathBuf::from(cstr_to_str(app_dir_utf8));
        let payload: LocksmithShowPayload =
            serde_json::from_str(cstr_to_str(show_json_utf8)).unwrap_or_default();
        let appearance: AppearancePayload =
            serde_json::from_str(cstr_to_str(appearance_json_utf8)).unwrap_or_default();
        runtime::run_file_locksmith_blocking(app_dir, payload, appearance)
    }))
    .unwrap_or(1)
}
