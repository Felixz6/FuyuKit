mod browser;
mod manager;
mod model;

use manager::{DownloadManager, EventEmitter};
use model::AddDownloadRequest;
use serde_json::{Value, json};
use std::ffi::{CStr, CString, c_char, c_void};
use std::path::PathBuf;
use std::sync::{Arc, Mutex, OnceLock};

pub type EventCallback = extern "C" fn(
    event_name: *const c_char,
    payload_json: *const c_char,
    user_data: *mut c_void,
);

struct SendPtr(*mut c_void);
unsafe impl Send for SendPtr {}
unsafe impl Sync for SendPtr {}

static INSTANCE: OnceLock<Mutex<Option<Arc<DownloadManager>>>> = OnceLock::new();

fn slot() -> &'static Mutex<Option<Arc<DownloadManager>>> {
    INSTANCE.get_or_init(|| Mutex::new(None))
}

fn cstr_to_opt_str(ptr: *const c_char) -> Option<String> {
    if ptr.is_null() {
        return None;
    }
    unsafe { CStr::from_ptr(ptr) }
        .to_str()
        .ok()
        .map(str::to_owned)
}

fn to_c_string_ptr(s: &str) -> *mut c_char {
    CString::new(s)
        .unwrap_or_else(|_| CString::new("{}").unwrap())
        .into_raw()
}

/// Initialize the FuyuKit download manager singleton and start the mdm-ipc browser handoff listener.
#[unsafe(no_mangle)]
pub extern "C" fn fuyu_downloader_init(
    host_exe_utf8: *const c_char,
    callback: Option<EventCallback>,
    user_data: *mut c_void,
) -> i32 {
    let host_exe = cstr_to_opt_str(host_exe_utf8)
        .filter(|s| !s.trim().is_empty())
        .map(PathBuf::from);
    let user_ptr = SendPtr(user_data);

    let emitter: EventEmitter = Arc::new(move |event_name: &str, payload_json: &str| {
        let send_ptr = &user_ptr;
        if let Some(cb) = callback {
            if let (Ok(c_ev), Ok(c_payload)) =
                (CString::new(event_name), CString::new(payload_json))
            {
                cb(c_ev.as_ptr(), c_payload.as_ptr(), send_ptr.0);
            }
        }
    });

    let mut guard = slot().lock().unwrap();
    if guard.is_some() {
        return 0;
    }

    match DownloadManager::new(host_exe, emitter) {
        Ok(mgr) => {
            *guard = Some(mgr);
            0
        }
        Err(_) => -1,
    }
}

/// Gracefully pause active downloads, flush state to disk, and stop background workers.
#[unsafe(no_mangle)]
pub extern "C" fn fuyu_downloader_shutdown() {
    let mgr = slot().lock().unwrap().take();
    if let Some(m) = mgr {
        m.shutdown();
    }
}

/// Invoke a downloader method with JSON params and receive a heap-allocated UTF-8 JSON response.
/// Caller must free the returned pointer with `fuyu_downloader_free_string`.
#[unsafe(no_mangle)]
pub extern "C" fn fuyu_downloader_invoke(
    method_utf8: *const c_char,
    params_json_utf8: *const c_char,
) -> *mut c_char {
    let method = match cstr_to_opt_str(method_utf8) {
        Some(m) => m,
        None => {
            return to_c_string_ptr(&json!({"ok": false, "error": "invalid method"}).to_string());
        }
    };

    let params: Value = cstr_to_opt_str(params_json_utf8)
        .and_then(|s| serde_json::from_str(&s).ok())
        .unwrap_or_else(|| json!({}));

    let mgr_opt = slot().lock().unwrap().clone();
    let Some(mgr) = mgr_opt else {
        return to_c_string_ptr(
            &json!({"ok": false, "error": "downloader engine not initialized"}).to_string(),
        );
    };

    let result: Result<Value, String> = match method.as_str() {
        "getState" => serde_json::to_value(mgr.get_state()).map_err(|e| e.to_string()),
        "add" => serde_json::from_value::<AddDownloadRequest>(params)
            .map_err(|e| format!("invalid add request: {e}"))
            .and_then(|req| mgr.add_download(req))
            .and_then(|rec| serde_json::to_value(rec).map_err(|e| e.to_string())),
        "confirmHandoff" => {
            let handoff_id = params
                .get("handoffId")
                .and_then(|v| v.as_u64())
                .unwrap_or(0);
            let file_name = params
                .get("fileName")
                .and_then(|v| v.as_str())
                .map(str::to_owned);
            let save_dir = params
                .get("saveDir")
                .and_then(|v| v.as_str())
                .map(str::to_owned);
            let max_connections = params
                .get("maxConnections")
                .and_then(|v| v.as_u64())
                .map(|v| v as u32);
            let start_immediately = params.get("startImmediately").and_then(|v| v.as_bool());
            let category_id = params
                .get("categoryId")
                .and_then(|v| v.as_str())
                .map(str::to_owned);
            mgr.confirm_handoff(
                handoff_id,
                file_name,
                save_dir,
                max_connections,
                start_immediately,
                category_id,
            )
            .and_then(|rec| serde_json::to_value(rec).map_err(|e| e.to_string()))
        }
        "dismissHandoff" => {
            let handoff_id = params
                .get("handoffId")
                .and_then(|v| v.as_u64())
                .unwrap_or(0);
            mgr.dismiss_handoff(handoff_id);
            Ok(json!({"dismissed": true}))
        }
        "pause" => {
            let id = params.get("id").and_then(|v| v.as_u64()).unwrap_or(0);
            mgr.pause_download(id)
                .and_then(|rec| serde_json::to_value(rec).map_err(|e| e.to_string()))
        }
        "resume" => {
            let id = params.get("id").and_then(|v| v.as_u64()).unwrap_or(0);
            mgr.resume_download(id)
                .and_then(|rec| serde_json::to_value(rec).map_err(|e| e.to_string()))
        }
        "remove" => {
            let id = params.get("id").and_then(|v| v.as_u64()).unwrap_or(0);
            let delete_file = params
                .get("deleteFile")
                .and_then(|v| v.as_bool())
                .unwrap_or(false);
            mgr.remove_download(id, delete_file)
                .map(|_| json!({"removed": true}))
        }
        "setSpeedLimit" => {
            let id = params.get("id").and_then(|v| v.as_u64()).unwrap_or(0);
            let limit_kbps = params
                .get("limitKbps")
                .and_then(|v| v.as_u64())
                .unwrap_or(0);
            mgr.set_task_speed_limit(id, limit_kbps)
                .map(|_| json!({"updated": true}))
        }
        "updateSettings" => mgr
            .update_settings(params)
            .and_then(|s| serde_json::to_value(s).map_err(|e| e.to_string())),
        "browserStatus" => serde_json::to_value(mgr.browser_status()).map_err(|e| e.to_string()),
        "browserRegister" => mgr
            .browser_register()
            .and_then(|s| serde_json::to_value(s).map_err(|e| e.to_string())),
        "browserUnregister" => mgr
            .browser_unregister()
            .and_then(|s| serde_json::to_value(s).map_err(|e| e.to_string())),
        "browserRepair" => mgr
            .browser_repair()
            .and_then(|s| serde_json::to_value(s).map_err(|e| e.to_string())),
        "probe" => {
            let url = params
                .get("url")
                .and_then(|v| v.as_str())
                .unwrap_or_default();
            let referer = params
                .get("referer")
                .and_then(|v| v.as_str())
                .map(str::to_owned);
            let cookies = params
                .get("cookies")
                .and_then(|v| v.as_str())
                .map(str::to_owned);
            let user_agent = params
                .get("userAgent")
                .and_then(|v| v.as_str())
                .map(str::to_owned);
            mgr.probe_url(url, referer, cookies, user_agent)
                .and_then(|res| serde_json::to_value(res).map_err(|e| e.to_string()))
        }
        "clearCompleted" => Ok(json!({"removed": mgr.clear_completed()})),
        "refreshUrl" => {
            let id = params.get("id").and_then(|v| v.as_u64()).unwrap_or(0);
            let url = params
                .get("url")
                .and_then(|v| v.as_str())
                .unwrap_or_default();
            let auto_resume = params
                .get("autoResume")
                .and_then(|v| v.as_bool())
                .unwrap_or(true);
            mgr.refresh_url(id, url, auto_resume)
                .and_then(|rec| serde_json::to_value(rec).map_err(|e| e.to_string()))
        }
        "computeChecksum" => {
            let id = params.get("id").and_then(|v| v.as_u64()).unwrap_or(0);
            mgr.compute_checksum(id)
                .and_then(|res| serde_json::to_value(res).map_err(|e| e.to_string()))
        }
        "resolveCategory" => {
            let file_name = params
                .get("fileName")
                .and_then(|v| v.as_str())
                .unwrap_or_default();
            serde_json::to_value(mgr.resolve_category_for_file(file_name))
                .map_err(|e| e.to_string())
        }
        other => Err(format!("unknown downloader method: {other}")),
    };

    let response = match result {
        Ok(data) => json!({"ok": true, "data": data}),
        Err(err) => json!({"ok": false, "error": err}),
    };
    to_c_string_ptr(&response.to_string())
}

/// Free a string previously returned by `fuyu_downloader_invoke`.
#[unsafe(no_mangle)]
pub extern "C" fn fuyu_downloader_free_string(ptr: *mut c_char) {
    if !ptr.is_null() {
        unsafe {
            let _ = CString::from_raw(ptr);
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use model::{DownloaderSettings, PersistedStore};

    #[test]
    fn settings_serialize_compatible_with_mdm_capture_rules() {
        let store = PersistedStore {
            settings: DownloaderSettings {
                advanced_integration: true,
                capture_min_kb: 512,
                excluded_sites: "example.com *.internal.local".to_owned(),
                ..DownloaderSettings::default()
            },
            next_id: 1,
            tasks: Vec::new(),
        };
        let bytes = serde_json::to_vec(&store).unwrap();
        #[derive(serde::Deserialize)]
        struct Wrapper {
            settings: mdm_ipc::capture::CaptureRules,
        }
        let parsed: Wrapper = serde_json::from_slice(&bytes).unwrap();
        assert!(parsed.settings.advanced_integration);
        assert_eq!(parsed.settings.capture_min_kb, 512);
        assert!(parsed.settings.site_excluded("https://sub.example.com/file.zip"));
    }

    #[test]
    fn category_routing_and_directory_memory_work() {
        let mut settings = DownloaderSettings {
            default_save_dir: r"D:\Download".to_owned(),
            ..DownloaderSettings::default()
        };

        let r_zip = manager::resolve_category_and_dir(&settings, "archive.ZIP", None);
        assert_eq!(r_zip.category_id.as_deref(), Some("compressed"));
        assert!(r_zip.save_dir.ends_with("Compressed"));

        let r_split = manager::resolve_category_and_dir(&settings, "backup.part.r01", None);
        assert_eq!(r_split.category_id.as_deref(), Some("compressed"));

        let r_doc = manager::resolve_category_and_dir(&settings, "paper.pdf", None);
        assert_eq!(r_doc.category_id.as_deref(), Some("documents"));

        // Remembering a custom folder for documents updates future matches
        manager::remember_save_dir_for_file(&mut settings, "paper.pdf", Some("documents"), r"E:\Papers");
        let r_doc2 = manager::resolve_category_and_dir(&settings, "report.docx", None);
        assert_eq!(r_doc2.save_dir, r"E:\Papers");

        // Uncategorized extension directory memory
        manager::remember_save_dir_for_file(&mut settings, "model.gguf", None, r"F:\Models");
        let r_gguf = manager::resolve_category_and_dir(&settings, "qwen.gguf", None);
        assert_eq!(r_gguf.category_id, None);
        assert_eq!(r_gguf.save_dir, r"F:\Models");
    }
}
