// ─────────────────────────────────────────────────────────────────────────────
// protocol.rs — Tools3000_NativeUi.dll JSON 协议 DTO（外观 / 搜索窗 / 托盘控制舱）
// ─────────────────────────────────────────────────────────────────────────────

use serde::{Deserialize, Serialize};
use std::collections::HashMap;

#[derive(Debug, Clone, Default, Deserialize, Serialize)]
#[serde(rename_all = "camelCase")]
pub struct AppearancePayload {
    #[serde(default)]
    pub dark: bool,
    #[serde(default = "default_accent")]
    pub accent_hex: String,
    #[serde(default)]
    pub accent_id: String,
    #[serde(default = "default_lang")]
    pub language: String,
    #[serde(default)]
    pub rtl_override: Option<bool>,
    #[serde(default)]
    pub custom_strings: HashMap<String, String>,
}

fn default_accent() -> String {
    "#3b82f6".to_string()
}
fn default_lang() -> String {
    "zh-CN".to_string()
}

// ── SearchWindow DTOs ────────────────────────────────────────────────────────

#[derive(Debug, Clone, Default, Deserialize, Serialize)]
#[serde(rename_all = "camelCase")]
pub struct SearchShowPayload {
    #[serde(default)]
    pub x: i32,
    #[serde(default)]
    pub y: i32,
    #[serde(default)]
    pub width: i32,
    #[serde(default)]
    pub height: i32,
    #[serde(default)]
    pub maximized: bool,
    #[serde(default)]
    pub pinned: bool,
    #[serde(default)]
    pub folder_scope: String,
    #[serde(default)]
    pub focus_input: bool,
}

#[derive(Debug, Clone, Default, Deserialize, Serialize)]
#[serde(rename_all = "camelCase")]
pub struct SearchResultItemDto {
    #[serde(default)]
    pub name: String,
    #[serde(default)]
    pub path: String,
    #[serde(default)]
    pub directory: String,
    #[serde(default)]
    pub is_directory: bool,
    #[serde(default)]
    pub size: u64,
    #[serde(default)]
    pub size_text: String,
    #[serde(default)]
    pub modified_text: String,
    #[serde(default)]
    pub result_type: String, // "file" | "folder" | "app" | "bookmark" | "command"
    #[serde(default)]
    pub ext: String,
    #[serde(default)]
    pub snippet: String,
    #[serde(default)]
    pub run_count: u32,
}

#[derive(Debug, Clone, Default, Deserialize, Serialize)]
#[serde(rename_all = "camelCase")]
pub struct SearchResultsPayload {
    #[serde(default)]
    pub request_seq: u64,
    #[serde(default)]
    pub query: String,
    #[serde(default)]
    pub items: Vec<SearchResultItemDto>,
    #[serde(default)]
    pub total_indexed_files: u64,
    #[serde(default)]
    pub elapsed_ms: u64,
    #[serde(default)]
    pub loading: bool,
    #[serde(default)]
    pub service_starting: bool,
    #[serde(default)]
    pub service_available: bool,
    #[serde(default)]
    pub status_message: String,
    #[serde(default)]
    pub progress_percent: i32, // -1 = hidden, 0 = indeterminate, 1..100 = determinate
}

#[derive(Debug, Clone, Default, Deserialize, Serialize)]
#[serde(rename_all = "camelCase")]
pub struct SearchHistoryEntryDto {
    #[serde(default)]
    pub search: String,
    #[serde(default)]
    pub count: u32,
}

#[derive(Debug, Clone, Default, Deserialize, Serialize)]
#[serde(rename_all = "camelCase")]
pub struct SearchStatePayload {
    #[serde(default)]
    pub pinned: Option<bool>,
    #[serde(default)]
    pub maximized: Option<bool>,
    #[serde(default)]
    pub folder_scope: Option<String>,
    #[serde(default)]
    pub active_category: Option<String>,
    #[serde(default)]
    pub query: Option<String>,
    #[serde(default)]
    pub sort_field: Option<String>,
    #[serde(default)]
    pub sort_desc: Option<bool>,
    #[serde(default)]
    pub density: Option<String>, // "compact" | "standard" | "comfortable"
    #[serde(default)]
    pub live_refresh: Option<bool>,
    #[serde(default)]
    pub history: Option<Vec<SearchHistoryEntryDto>>,
}

// ── TrayWindow DTOs ──────────────────────────────────────────────────────────

#[derive(Debug, Clone, Default, Deserialize, Serialize)]
#[serde(rename_all = "camelCase")]
pub struct TrayShowPayload {
    #[serde(default)]
    pub anchor_x: i32,
    #[serde(default)]
    pub anchor_y: i32,
    #[serde(default)]
    pub work_left: i32,
    #[serde(default)]
    pub work_top: i32,
    #[serde(default)]
    pub work_right: i32,
    #[serde(default)]
    pub work_bottom: i32,
    #[serde(default)]
    pub dpi: u32,
}

#[derive(Debug, Clone, Default, Deserialize, Serialize)]
#[serde(rename_all = "camelCase")]
pub struct TrayModuleItemDto {
    #[serde(default)]
    pub id: String,
    #[serde(default)]
    pub plugin_id: String,
    #[serde(default)]
    pub label: String,
    #[serde(default)]
    pub sub_label: String,
    #[serde(default)]
    pub active: bool,
    #[serde(default)]
    pub wide: bool,
}

#[derive(Debug, Clone, Default, Deserialize, Serialize)]
#[serde(rename_all = "camelCase")]
pub struct TrayPinGroupDto {
    #[serde(default)]
    pub id: i32,
    #[serde(default)]
    pub label: String,
    #[serde(default)]
    pub count: i32,
    #[serde(default)]
    pub color_hex: String,
    #[serde(default)]
    pub active: bool,
}

#[derive(Debug, Clone, Default, Deserialize, Serialize)]
#[serde(rename_all = "camelCase")]
pub struct TrayStatePayload {
    #[serde(default)]
    pub modules: Vec<TrayModuleItemDto>,
    #[serde(default)]
    pub active_module_count: i32,
    #[serde(default)]
    pub total_module_count: i32,
    #[serde(default)]
    pub capture_active: bool,
    #[serde(default)]
    pub search_active: bool,
    #[serde(default)]
    pub clipboard_active: bool,
    #[serde(default)]
    pub remote_boost_active: bool,
    #[serde(default)]
    pub elevated: bool,
    #[serde(default)]
    pub elevating: bool,
    #[serde(default)]
    pub pending_restart: bool,
    #[serde(default)]
    pub update_badge_visible: bool,
    #[serde(default)]
    pub update_status: String, // "idle" | "available" | "downloading" | "ready"
    #[serde(default)]
    pub update_version: String,
    #[serde(default)]
    pub update_progress: i32,
    #[serde(default)]
    pub update_ready_to_install: bool,
    #[serde(default)]
    pub shortcut_screenshot: String,
    #[serde(default)]
    pub shortcut_recording: String,
    #[serde(default)]
    pub shortcut_pin_paste: String,
    #[serde(default)]
    pub shortcut_search: String,
    #[serde(default)]
    pub shortcut_clipboard: String,
    #[serde(default)]
    pub shortcut_emergency_flush: String,
    #[serde(default)]
    pub pin_total_count: i32,
    #[serde(default)]
    pub pin_all_hidden: bool,
    #[serde(default)]
    pub pin_groups: Vec<TrayPinGroupDto>,
}

// ── FileLocksmith DTOs ───────────────────────────────────────────────────────

#[derive(Debug, Clone, Default, Deserialize, Serialize)]
#[serde(rename_all = "camelCase")]
pub struct LocksmithShowPayload {
    #[serde(default)]
    pub target_path: String,
    #[serde(default)]
    pub x: i32,
    #[serde(default)]
    pub y: i32,
    #[serde(default)]
    pub width: i32,
    #[serde(default)]
    pub height: i32,
}

// ── QuickTranslate DTOs ──────────────────────────────────────────────────────

#[derive(Debug, Clone, Default, Deserialize, Serialize)]
#[serde(rename_all = "camelCase")]
pub struct TranslateStatePayload {
    #[serde(default)]
    pub state: String, // "loading" | "ready" | "error"
    #[serde(default)]
    pub from_clipboard: bool,
    #[serde(default)]
    pub pinned: bool,
    #[serde(default)]
    pub source_lang_label: String,
    #[serde(default)]
    pub target_lang_label: String,
    #[serde(default)]
    pub source_text: String,
    #[serde(default)]
    pub translated_text: String,
    #[serde(default)]
    pub loading_stage_text: String,
    #[serde(default)]
    pub error_text: String,
    #[serde(default)]
    pub provider_label: String,
    #[serde(default)]
    pub provider_detail: String,
    #[serde(default)]
    pub anchor_x: i32,
    #[serde(default)]
    pub anchor_y: i32,
    #[serde(default)]
    pub work_left: i32,
    #[serde(default)]
    pub work_top: i32,
    #[serde(default)]
    pub work_right: i32,
    #[serde(default)]
    pub work_bottom: i32,
    #[serde(default)]
    pub dpi: u32,
    #[serde(default)]
    pub reposition: bool,
}
