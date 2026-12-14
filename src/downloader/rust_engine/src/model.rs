use mdm_ipc::capture::{DEFAULT_AUTO_TYPES, DEFAULT_EXCLUDED_SITES};
use serde::{Deserialize, Serialize};
use std::collections::HashMap;
use std::path::PathBuf;

/// Category rule matching file extensions to a dedicated save directory (aligned with MDM / IDM).
#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "camelCase")]
pub struct DownloadCategory {
    pub id: String,
    pub name: String,
    pub extensions: String,
    #[serde(default)]
    pub save_dir: String,
    #[serde(default)]
    pub builtin: bool,
}

pub fn default_categories() -> Vec<DownloadCategory> {
    vec![
        DownloadCategory {
            id: "compressed".to_owned(),
            name: "Compressed".to_owned(),
            extensions: "ZIP RAR R0* R1* ARJ GZ SIT SITX SEA ACE BZ2 7Z TAR XZ ZST LZ LZMA LZ4 TGZ TBZ2 TXZ CAB ISO IMG VHD VHDX VMDK QCOW2 WIM ESD".to_owned(),
            save_dir: String::new(),
            builtin: true,
        },
        DownloadCategory {
            id: "documents".to_owned(),
            name: "Documents".to_owned(),
            extensions: "DOC PDF PPT PPS DOCX PPTX XLS XLSX ODT ODS ODP CSV MD EPUB MOBI AZW3 DJVU".to_owned(),
            save_dir: String::new(),
            builtin: true,
        },
        DownloadCategory {
            id: "music".to_owned(),
            name: "Music".to_owned(),
            extensions: "MP3 WAV WMA MPA RAM RA AAC AIF M4A TSA FLAC OPUS AIFF M4B".to_owned(),
            save_dir: String::new(),
            builtin: true,
        },
        DownloadCategory {
            id: "programs".to_owned(),
            name: "Programs".to_owned(),
            extensions: "EXE MSI MSIX MSIXBUNDLE APPX APPXBUNDLE APK APKS XAPK AAB IPA APPIMAGE DEB RPM FLATPAK SNAP DMG PKG RUN JAR".to_owned(),
            save_dir: String::new(),
            builtin: true,
        },
        DownloadCategory {
            id: "video".to_owned(),
            name: "Video".to_owned(),
            extensions: "AVI MPG MPE MPEG ASF WMV MOV QT RM MP4 FLV M4V WEBM OGV OGG MKV TS TSV M2TS MTS".to_owned(),
            save_dir: String::new(),
            builtin: true,
        },
    ]
}

#[derive(Clone, Debug, Serialize, Deserialize)]
#[serde(rename_all = "camelCase")]
pub struct CategoryResolution {
    #[serde(skip_serializing_if = "Option::is_none")]
    pub category_id: Option<String>,
    #[serde(skip_serializing_if = "Option::is_none")]
    pub category_name: Option<String>,
    pub save_dir: String,
}

/// Persisted settings stored inside `%APPDATA%\misterdownloadmanager\downloads.json`
/// under the `settings` key so `misterdownloadmanager-nmhost.exe` reads our rules
/// directly via `mdm_ipc::capture::CaptureRules::load()`.
#[derive(Clone, Debug, Serialize, Deserialize)]
#[serde(default)]
pub struct DownloaderSettings {
    // ── Fields read directly by mdm_ipc::capture::CaptureRules ──
    pub advanced_integration: bool,
    pub browsers: Vec<(String, bool)>,
    pub auto_types: String,
    pub excluded_sites: String,
    pub excluded_addresses: Vec<String>,
    pub video_panel: bool,
    pub video_panel_sites: String,
    pub video_panel_compact: bool,
    pub video_panel_full: bool,
    pub video_panel_scale: u16,
    pub capture_opened: bool,
    pub capture_min_kb: u64,
    pub torrent_handler: Option<bool>,
    pub torrent_save_file: bool,

    // ── FuyuKit download engine preferences ──
    pub default_save_dir: String,
    pub max_concurrent: usize,
    pub max_connections: u32,
    pub global_speed_limit_kbps: u64,
    pub silent_browser_capture: bool,
    pub clipboard_sniffing: bool,

    // ── Category-based routing & save-directory memory ──
    pub category_routing_enabled: bool,
    pub remember_last_dir_by_category: bool,
    pub categories: Vec<DownloadCategory>,
    pub extension_dir_memory: HashMap<String, String>,
}

impl Default for DownloaderSettings {
    fn default() -> Self {
        let default_dir = dirs::download_dir()
            .or_else(dirs::home_dir)
            .unwrap_or_else(|| PathBuf::from("."))
            .to_string_lossy()
            .into_owned();

        Self {
            advanced_integration: true,
            browsers: Vec::new(),
            auto_types: DEFAULT_AUTO_TYPES.to_owned(),
            excluded_sites: DEFAULT_EXCLUDED_SITES.to_owned(),
            excluded_addresses: Vec::new(),
            video_panel: false,
            video_panel_sites: String::new(),
            video_panel_compact: false,
            video_panel_full: false,
            video_panel_scale: 100,
            capture_opened: true,
            capture_min_kb: 0,
            torrent_handler: Some(false),
            torrent_save_file: false,
            default_save_dir: default_dir,
            max_concurrent: 3,
            max_connections: 8,
            global_speed_limit_kbps: 0,
            silent_browser_capture: false,
            clipboard_sniffing: true,
            category_routing_enabled: true,
            remember_last_dir_by_category: true,
            categories: default_categories(),
            extension_dir_memory: HashMap::new(),
        }
    }
}

#[derive(Clone, Copy, Debug, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "lowercase")]
pub enum TaskStatus {
    Queued,
    Probing,
    Downloading,
    Verifying,
    Paused,
    Completed,
    Failed,
}

#[derive(Clone, Copy, Debug, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "camelCase")]
pub struct SegmentSnapshot {
    pub start: u64,
    pub cursor: u64,
    pub end: u64,
}

#[derive(Clone, Debug, Serialize, Deserialize)]
#[serde(rename_all = "camelCase")]
pub struct TaskEventRecord {
    pub seq: u64,
    pub time_ms: u64,
    pub text: String,
}

#[derive(Clone, Debug, Serialize, Deserialize)]
#[serde(rename_all = "camelCase")]
pub struct ProbeResult {
    pub url: String,
    pub final_url: String,
    pub file_name: String,
    #[serde(skip_serializing_if = "Option::is_none")]
    pub size: Option<u64>,
    pub web_page: bool,
}

#[derive(Clone, Debug, Serialize, Deserialize)]
#[serde(rename_all = "camelCase")]
pub struct ChecksumResult {
    pub md5: String,
    pub sha1: String,
    pub sha256: String,
    pub bytes: u64,
}

#[derive(Clone, Debug, Serialize, Deserialize)]
#[serde(rename_all = "camelCase")]
pub struct DownloadTaskRecord {
    pub id: u64,
    pub url: String,
    #[serde(skip_serializing_if = "Option::is_none")]
    pub final_url: Option<String>,
    pub file_name: String,
    pub save_dir: String,
    pub save_path: String,
    #[serde(skip_serializing_if = "Option::is_none")]
    pub size: Option<u64>,
    pub downloaded: u64,
    pub speed_bps: u64,
    #[serde(skip_serializing_if = "Option::is_none")]
    pub eta_secs: Option<u64>,
    pub status: TaskStatus,
    #[serde(skip_serializing_if = "Option::is_none")]
    pub error: Option<String>,
    pub max_connections: u32,
    pub active_connections: u32,
    #[serde(skip_serializing_if = "Option::is_none")]
    pub resumable: Option<bool>,
    pub speed_limit_kbps: u64,
    pub created_at_ms: u64,
    #[serde(skip_serializing_if = "Option::is_none")]
    pub completed_at_ms: Option<u64>,
    #[serde(skip_serializing_if = "Option::is_none")]
    pub referer: Option<String>,
    #[serde(skip_serializing_if = "Option::is_none")]
    pub page_url: Option<String>,
    #[serde(skip_serializing_if = "Option::is_none")]
    pub user_agent: Option<String>,
    #[serde(skip_serializing_if = "Option::is_none")]
    pub cookies: Option<String>,
    #[serde(skip_serializing_if = "Option::is_none")]
    pub mime: Option<String>,
    #[serde(skip_serializing_if = "Option::is_none")]
    pub source_browser: Option<String>,
    #[serde(skip_serializing_if = "Option::is_none")]
    pub category_id: Option<String>,
    #[serde(skip_serializing_if = "Option::is_none")]
    pub category_name: Option<String>,
    #[serde(default, skip_serializing_if = "Vec::is_empty")]
    pub segments: Vec<SegmentSnapshot>,
    #[serde(default, skip_serializing_if = "Vec::is_empty")]
    pub events: Vec<TaskEventRecord>,
}

#[derive(Clone, Debug, Default, Serialize, Deserialize)]
pub struct PersistedStore {
    #[serde(default)]
    pub settings: DownloaderSettings,
    #[serde(default)]
    pub next_id: u64,
    #[serde(default)]
    pub tasks: Vec<DownloadTaskRecord>,
}

#[derive(Clone, Debug, Serialize, Deserialize)]
#[serde(rename_all = "camelCase")]
pub struct AddDownloadRequest {
    pub url: String,
    #[serde(default)]
    pub final_url: Option<String>,
    #[serde(default)]
    pub file_name: Option<String>,
    #[serde(default)]
    pub save_dir: Option<String>,
    #[serde(default)]
    pub referer: Option<String>,
    #[serde(default)]
    pub page_url: Option<String>,
    #[serde(default)]
    pub cookies: Option<String>,
    #[serde(default)]
    pub user_agent: Option<String>,
    #[serde(default)]
    pub size: Option<u64>,
    #[serde(default)]
    pub mime: Option<String>,
    #[serde(default)]
    pub max_connections: Option<u32>,
    #[serde(default)]
    pub speed_limit_kbps: Option<u64>,
    #[serde(default)]
    pub start_immediately: Option<bool>,
    #[serde(default)]
    pub source_browser: Option<String>,
    #[serde(default)]
    pub category_id: Option<String>,
    #[serde(default)]
    pub remember_dir: Option<bool>,
}

#[derive(Clone, Debug, Serialize, Deserialize)]
#[serde(rename_all = "camelCase")]
pub struct BrowserHandoffPayload {
    pub handoff_id: u64,
    pub url: String,
    #[serde(skip_serializing_if = "Option::is_none")]
    pub final_url: Option<String>,
    pub file_name: String,
    pub save_dir: String,
    #[serde(skip_serializing_if = "Option::is_none")]
    pub size: Option<u64>,
    #[serde(skip_serializing_if = "Option::is_none")]
    pub mime: Option<String>,
    #[serde(skip_serializing_if = "Option::is_none")]
    pub referer: Option<String>,
    #[serde(skip_serializing_if = "Option::is_none")]
    pub page_url: Option<String>,
    #[serde(skip_serializing_if = "Option::is_none")]
    pub cookies: Option<String>,
    #[serde(skip_serializing_if = "Option::is_none")]
    pub user_agent: Option<String>,
    pub max_connections: u32,
    #[serde(skip_serializing_if = "Option::is_none")]
    pub category_id: Option<String>,
    #[serde(skip_serializing_if = "Option::is_none")]
    pub category_name: Option<String>,
}

#[derive(Clone, Debug, Serialize, Deserialize)]
#[serde(rename_all = "camelCase")]
pub struct SeenBrowserInfo {
    pub name: String,
    pub extension_version: String,
}

#[derive(Clone, Debug, Serialize, Deserialize)]
#[serde(rename_all = "camelCase")]
pub struct BrowserIntegrationStatus {
    pub nmhost_found: bool,
    pub nmhost_path: String,
    pub registered: bool,
    pub extension_connected: bool,
    pub seen_browsers: Vec<SeenBrowserInfo>,
    pub chrome_store_url: String,
    pub firefox_store_url: String,
    pub extension_folder: String,
    pub extension_folder_exists: bool,
    pub ipc_listening: bool,
}

#[derive(Clone, Debug, Serialize, Deserialize)]
#[serde(rename_all = "camelCase")]
pub struct DownloaderStateSnapshot {
    pub tasks: Vec<DownloadTaskRecord>,
    pub total_speed_bps: u64,
    pub active_count: usize,
    pub queued_count: usize,
    pub completed_count: usize,
    pub settings: DownloaderSettings,
}
