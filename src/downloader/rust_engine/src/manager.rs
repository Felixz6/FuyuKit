use crate::browser;
use crate::model::{
    AddDownloadRequest, BrowserHandoffPayload, BrowserIntegrationStatus, CategoryResolution,
    ChecksumResult, DownloadCategory, DownloadTaskRecord, DownloaderSettings,
    DownloaderStateSnapshot, PersistedStore, ProbeResult, SegmentSnapshot, TaskEventRecord,
    TaskStatus, default_categories,
};
use mdm_engine::download::State as EngineState;
use mdm_engine::verify::{Algo as VerifyAlgo, digest as verify_digest};
use mdm_engine::{Destination, Download, Options, Request};
use mdm_ipc::Command as IpcCommand;
use reqwest::header::{COOKIE, HeaderMap, HeaderValue, REFERER, USER_AGENT};
use std::collections::HashMap;
use std::path::{Path, PathBuf};
use std::sync::atomic::{AtomicBool, AtomicU64, Ordering};
use std::sync::{Arc, Condvar, Mutex};
use std::time::{Duration, Instant, SystemTime, UNIX_EPOCH};
use url::Url;

pub type EventEmitter = Arc<dyn Fn(&str, &str) + Send + Sync>;

struct ActiveTask {
    download: Download,
    last_bytes: u64,
    last_sample: Instant,
    smoothed_bps: f64,
}

struct Inner {
    store: PersistedStore,
    active: HashMap<u64, ActiveTask>,
    host_exe: Option<PathBuf>,
    ipc_listening: bool,
    pending_handoffs: HashMap<u64, BrowserHandoffPayload>,
}

pub struct DownloadManager {
    rt: tokio::runtime::Runtime,
    inner: Arc<Mutex<Inner>>,
    notify_pair: Arc<(Mutex<bool>, Condvar)>,
    shutdown: Arc<AtomicBool>,
    emitter: EventEmitter,
    handoff_seq: AtomicU64,
}

fn now_ms() -> u64 {
    SystemTime::now()
        .duration_since(UNIX_EPOCH)
        .map(|d| d.as_millis() as u64)
        .unwrap_or(0)
}

fn system_time_to_ms(t: SystemTime) -> u64 {
    t.duration_since(UNIX_EPOCH)
        .map(|d| d.as_millis() as u64)
        .unwrap_or(0)
}

fn bytes_to_hex(bytes: &[u8]) -> String {
    let mut out = String::with_capacity(bytes.len() * 2);
    for b in bytes {
        use std::fmt::Write;
        let _ = write!(&mut out, "{b:02x}");
    }
    out
}

fn store_path() -> PathBuf {
    mdm_ipc::data_dir()
        .unwrap_or_else(|| {
            dirs::config_dir()
                .unwrap_or_else(|| PathBuf::from("."))
                .join("misterdownloadmanager")
        })
        .join("downloads.json")
}

fn load_store() -> PersistedStore {
    let path = store_path();
    let Ok(bytes) = std::fs::read(&path) else {
        return PersistedStore {
            settings: DownloaderSettings::default(),
            next_id: 1,
            tasks: Vec::new(),
        };
    };
    let mut store: PersistedStore = serde_json::from_slice(&bytes).unwrap_or_else(|_| PersistedStore {
        settings: DownloaderSettings::default(),
        next_id: 1,
        tasks: Vec::new(),
    });
    if store.next_id == 0 {
        store.next_id = store.tasks.iter().map(|t| t.id).max().unwrap_or(0) + 1;
    }
    if store.settings.categories.is_empty() {
        store.settings.categories = default_categories();
    }
    // Any task that was downloading when the previous process exited becomes paused so it can resume cleanly.
    for task in &mut store.tasks {
        if matches!(
            task.status,
            TaskStatus::Downloading | TaskStatus::Probing | TaskStatus::Verifying
        ) {
            task.status = TaskStatus::Paused;
            task.speed_bps = 0;
            task.eta_secs = None;
            task.active_connections = 0;
        }
    }
    store
}

fn save_store(store: &PersistedStore) {
    let path = store_path();
    if let Some(parent) = path.parent() {
        let _ = std::fs::create_dir_all(parent);
    }
    if let Ok(json) = serde_json::to_vec_pretty(store) {
        let tmp = path.with_extension("json.tmp");
        if std::fs::write(&tmp, &json).is_ok() {
            let _ = std::fs::rename(&tmp, &path);
        } else {
            let _ = std::fs::write(&path, &json);
        }
    }
}

fn infer_file_name(url_str: &str, explicit_name: Option<&str>) -> String {
    if let Some(name) = explicit_name {
        let trimmed = name.trim();
        if !trimmed.is_empty() {
            return sanitize_file_name(trimmed);
        }
    }
    if let Ok(parsed) = Url::parse(url_str) {
        if let Some(seg) = parsed.path_segments().and_then(|mut s| s.next_back()) {
            let decoded = percent_decode_simple(seg);
            let trimmed = decoded.trim();
            if !trimmed.is_empty() && trimmed != "/" {
                return sanitize_file_name(trimmed);
            }
        }
        if let Some(host) = parsed.host_str() {
            return sanitize_file_name(&format!("{host}.bin"));
        }
    }
    "download.bin".to_owned()
}

fn percent_decode_simple(input: &str) -> String {
    let bytes = input.as_bytes();
    let mut out = Vec::with_capacity(bytes.len());
    let mut i = 0;
    while i < bytes.len() {
        if bytes[i] == b'%' && i + 2 < bytes.len() {
            if let Ok(hex_str) = std::str::from_utf8(&bytes[i + 1..i + 3]) {
                if let Ok(val) = u8::from_str_radix(hex_str, 16) {
                    out.push(val);
                    i += 3;
                    continue;
                }
            }
        }
        out.push(bytes[i]);
        i += 1;
    }
    String::from_utf8_lossy(&out).into_owned()
}

fn sanitize_file_name(name: &str) -> String {
    let cleaned: String = name
        .chars()
        .map(|c| match c {
            '<' | '>' | ':' | '"' | '/' | '\\' | '|' | '?' | '*' => '_',
            c if c.is_control() => '_',
            other => other,
        })
        .collect();
    let trimmed = cleaned.trim().trim_matches('.');
    if trimmed.is_empty() {
        "download.bin".to_owned()
    } else {
        trimmed.to_owned()
    }
}

pub fn extract_file_extension(file_name: &str) -> Option<String> {
    let base = file_name.trim().trim_end_matches('.');
    let (_, ext) = base.rsplit_once('.')?;
    let ext = ext.trim();
    if ext.is_empty() || ext.len() > 24 || ext.contains([' ', '/', '\\']) {
        return None;
    }
    Some(ext.to_ascii_lowercase())
}

fn extension_matches_token(ext_lower: &str, token: &str) -> bool {
    let tok = token.trim().trim_start_matches('.').to_ascii_lowercase();
    if tok.is_empty() {
        return false;
    }
    if let Some(prefix) = tok.strip_suffix('*') {
        !prefix.is_empty() && ext_lower.starts_with(prefix)
    } else {
        ext_lower == tok
    }
}

fn category_matches_ext(cat: &DownloadCategory, ext_lower: &str) -> bool {
    cat.extensions
        .split(|c: char| c.is_whitespace() || c == ',' || c == ';')
        .any(|tok| extension_matches_token(ext_lower, tok))
}

fn effective_category_dir(settings: &DownloaderSettings, cat: &DownloadCategory) -> String {
    let trimmed = cat.save_dir.trim();
    if !trimmed.is_empty() {
        return trimmed.to_owned();
    }
    let folder_name = sanitize_file_name(&cat.name);
    Path::new(&settings.default_save_dir)
        .join(folder_name)
        .to_string_lossy()
        .into_owned()
}

pub fn resolve_category_and_dir(
    settings: &DownloaderSettings,
    file_name: &str,
    explicit_category_id: Option<&str>,
) -> CategoryResolution {
    // 1. Explicit category override (e.g. user selected category in dropdown)
    if let Some(cid) = explicit_category_id.filter(|s| !s.trim().is_empty()) {
        if let Some(cat) = settings.categories.iter().find(|c| c.id == cid) {
            return CategoryResolution {
                category_id: Some(cat.id.clone()),
                category_name: Some(cat.name.clone()),
                save_dir: effective_category_dir(settings, cat),
            };
        }
    }

    let ext = extract_file_extension(file_name);

    // 2. Automatic category routing by extension (custom categories first, then built-in)
    if settings.category_routing_enabled {
        if let Some(ref ext_lower) = ext {
            if let Some(cat) = settings
                .categories
                .iter()
                .filter(|c| !c.builtin)
                .chain(settings.categories.iter().filter(|c| c.builtin))
                .find(|c| category_matches_ext(c, ext_lower))
            {
                return CategoryResolution {
                    category_id: Some(cat.id.clone()),
                    category_name: Some(cat.name.clone()),
                    save_dir: effective_category_dir(settings, cat),
                };
            }
        }
    }

    // 3. Fallback: remembered directory for uncategorized extension
    if settings.remember_last_dir_by_category {
        if let Some(ref ext_lower) = ext {
            if let Some(mem_dir) = settings.extension_dir_memory.get(ext_lower) {
                if !mem_dir.trim().is_empty() {
                    return CategoryResolution {
                        category_id: None,
                        category_name: None,
                        save_dir: mem_dir.clone(),
                    };
                }
            }
        }
    }

    CategoryResolution {
        category_id: None,
        category_name: None,
        save_dir: settings.default_save_dir.clone(),
    }
}

pub fn remember_save_dir_for_file(
    settings: &mut DownloaderSettings,
    file_name: &str,
    category_id: Option<&str>,
    chosen_dir: &str,
) {
    if !settings.remember_last_dir_by_category {
        return;
    }
    let dir_trimmed = chosen_dir.trim();
    if dir_trimmed.is_empty() {
        return;
    }
    if let Some(cid) = category_id.filter(|s| !s.trim().is_empty()) {
        if let Some(cat) = settings.categories.iter_mut().find(|c| c.id == cid) {
            cat.save_dir = dir_trimmed.to_owned();
            return;
        }
    }
    if let Some(ext_lower) = extract_file_extension(file_name) {
        if settings.category_routing_enabled {
            if let Some(cat) = settings
                .categories
                .iter_mut()
                .find(|c| !c.builtin && category_matches_ext(c, &ext_lower))
            {
                cat.save_dir = dir_trimmed.to_owned();
                return;
            }
            if let Some(cat) = settings
                .categories
                .iter_mut()
                .find(|c| c.builtin && category_matches_ext(c, &ext_lower))
            {
                cat.save_dir = dir_trimmed.to_owned();
                return;
            }
        }
        settings
            .extension_dir_memory
            .insert(ext_lower, dir_trimmed.to_owned());
    }
}

fn build_headers(task: &DownloadTaskRecord) -> HeaderMap {
    let mut headers = HeaderMap::new();
    if let Some(ref referer) = task.referer {
        if let Ok(val) = HeaderValue::from_str(referer) {
            headers.insert(REFERER, val);
        }
    }
    if let Some(ref cookies) = task.cookies {
        if let Ok(val) = HeaderValue::from_str(cookies) {
            headers.insert(COOKIE, val);
        }
    }
    if let Some(ref ua) = task.user_agent {
        if let Ok(val) = HeaderValue::from_str(ua) {
            headers.insert(USER_AGENT, val);
        }
    }
    headers
}

fn build_engine_options(task: &DownloadTaskRecord, settings: &DownloaderSettings) -> Options {
    let mut opts = Options::default();
    opts.proxy = mdm_engine::Proxy::System;
    opts.max_connections = task.max_connections.clamp(1, 32);
    if let Some(ref ua) = task.user_agent {
        if !ua.trim().is_empty() {
            opts.user_agent = ua.clone();
            opts.automatic_agent = false;
        }
    }
    if let Some(ref final_url) = task.final_url {
        if let Ok(parsed) = Url::parse(final_url) {
            opts.browser_final = Some(parsed);
        }
    }
    let effective_kbps = if task.speed_limit_kbps > 0 {
        task.speed_limit_kbps
    } else {
        settings.global_speed_limit_kbps
    };
    opts.speed_limit = if effective_kbps > 0 {
        Some(effective_kbps.saturating_mul(1024))
    } else {
        None
    };
    opts
}

impl DownloadManager {
    pub fn new(host_exe: Option<PathBuf>, emitter: EventEmitter) -> Result<Arc<Self>, String> {
        let rt = tokio::runtime::Builder::new_multi_thread()
            .worker_threads(2)
            .enable_all()
            .thread_name("fuyu-downloader-rt")
            .build()
            .map_err(|e| format!("failed to build tokio runtime: {e}"))?;

        let store = load_store();
        // Ensure downloads.json exists so nmhost reads up-to-date CaptureRules immediately.
        save_store(&store);

        // Sync app-path next to nmhost if present.
        if let Some(nmhost) = browser::locate_nmhost(host_exe.as_deref()) {
            browser::sync_nmhost_app_path(&nmhost, host_exe.as_deref());
        }

        let inner = Arc::new(Mutex::new(Inner {
            store,
            active: HashMap::new(),
            host_exe,
            ipc_listening: false,
            pending_handoffs: HashMap::new(),
        }));

        let notify_pair = Arc::new((Mutex::new(false), Condvar::new()));
        let shutdown = Arc::new(AtomicBool::new(false));

        let manager = Arc::new(Self {
            rt,
            inner,
            notify_pair,
            shutdown,
            emitter,
            handoff_seq: AtomicU64::new(1),
        });

        manager.start_ipc_listener();
        manager.start_monitor_thread();
        Ok(manager)
    }

    pub fn shutdown(&self) {
        self.shutdown.store(true, Ordering::SeqCst);
        self.wake_monitor();
        let mut guard = self.inner.lock().unwrap();
        for (_, active) in guard.active.drain() {
            active.download.cancel();
        }
        for task in &mut guard.store.tasks {
            if matches!(
                task.status,
                TaskStatus::Downloading | TaskStatus::Probing | TaskStatus::Verifying
            ) {
                task.status = TaskStatus::Paused;
                task.speed_bps = 0;
                task.eta_secs = None;
                task.active_connections = 0;
            }
        }
        save_store(&guard.store);
    }

    fn wake_monitor(&self) {
        let (lock, cvar) = &*self.notify_pair;
        let mut woken = lock.lock().unwrap();
        *woken = true;
        cvar.notify_all();
    }

    fn emit(&self, event_name: &str, payload: &impl serde::Serialize) {
        if let Ok(json) = serde_json::to_string(payload) {
            (self.emitter)(event_name, &json);
        }
    }

    fn start_ipc_listener(self: &Arc<Self>) {
        let (tx, rx) = std::sync::mpsc::channel::<mdm_ipc::Incoming>();
        let weak_self = Arc::downgrade(self);
        match mdm_ipc::serve(tx, move || {
            if let Some(mgr) = weak_self.upgrade() {
                mgr.wake_monitor();
            }
        }) {
            Ok(()) => {
                if let Ok(mut guard) = self.inner.lock() {
                    guard.ipc_listening = true;
                }
                let mgr = Arc::clone(self);
                let _ = std::thread::Builder::new()
                    .name("fuyu-mdm-ipc-handler".into())
                    .spawn(move || {
                        while let Ok(incoming) = rx.recv() {
                            if mgr.shutdown.load(Ordering::Relaxed) {
                                break;
                            }
                            mgr.handle_ipc_command(incoming.cmd, incoming.reply);
                        }
                    });
            }
            Err(_) => {
                if let Ok(mut guard) = self.inner.lock() {
                    guard.ipc_listening = false;
                }
            }
        }
    }

    fn handle_ipc_command(
        &self,
        cmd: IpcCommand,
        reply: Option<std::sync::mpsc::SyncSender<String>>,
    ) {
        if let Some(show_target) = cmd.show.as_deref() {
            if show_target.starts_with("options") {
                self.emit("downloader:openOptions", &serde_json::json!({}));
            } else {
                self.emit("downloader:openWindow", &serde_json::json!({}));
            }
            if let Some(tx) = reply {
                let _ = tx.send("ok".to_owned());
            }
            return;
        }

        if cmd.recent.is_some() {
            let state = self.get_state();
            if let Some(tx) = reply {
                let _ = tx.send(
                    serde_json::to_string(&serde_json::json!({
                        "downloads": state.tasks.iter().take(20).map(|t| serde_json::json!({
                            "id": t.id,
                            "name": t.file_name,
                            "url": t.url,
                            "size": t.size,
                            "downloaded": t.downloaded,
                            "speed": t.speed_bps,
                            "status": t.status,
                        })).collect::<Vec<_>>(),
                        "active": state.active_count,
                        "completed": state.completed_count,
                    }))
                    .unwrap_or_else(|_| "{}".to_owned()),
                );
            }
            return;
        }

        if let Some(act) = cmd.recent_act {
            let act_json = serde_json::to_value(&act).unwrap_or_default();
            let id = act_json.get("id").and_then(|v| v.as_u64()).unwrap_or(0);
            let action = act_json
                .get("act")
                .and_then(|v| v.as_str())
                .unwrap_or_default();
            let res = match action {
                "pause" => self.pause_download(id).map(|_| ()),
                "resume" => self.resume_download(id).map(|_| ()),
                "remove" => self.remove_download(id, false),
                "delete" => self.remove_download(id, true),
                _ => Ok(()),
            };
            if let Some(tx) = reply {
                let _ = tx.send(
                    serde_json::json!({
                        "done": res.is_ok(),
                        "why": res.err(),
                    })
                    .to_string(),
                );
            }
            return;
        }

        if let Some(url) = cmd.url {
            let file_name = infer_file_name(&url, cmd.name.as_deref());
            let (save_dir, category_id, category_name, max_connections, silent) = {
                let guard = self.inner.lock().unwrap();
                let resolved = resolve_category_and_dir(&guard.store.settings, &file_name, None);
                let final_dir = cmd
                    .dir
                    .filter(|d| !d.trim().is_empty())
                    .unwrap_or(resolved.save_dir);
                (
                    final_dir,
                    resolved.category_id,
                    resolved.category_name,
                    guard.store.settings.max_connections,
                    cmd.silent || guard.store.settings.silent_browser_capture,
                )
            };

            let merged_cookies = if cmd.cookies.is_some() {
                cmd.cookies
            } else if !cmd.cookie_jar.is_empty() {
                let joined = cmd
                    .cookie_jar
                    .iter()
                    .map(|c| format!("{}={}", c.name, c.value))
                    .collect::<Vec<_>>()
                    .join("; ");
                if joined.is_empty() { None } else { Some(joined) }
            } else {
                None
            };

            if silent {
                if let Ok(rec) = self.add_download(AddDownloadRequest {
                    url,
                    final_url: cmd.final_url,
                    file_name: Some(file_name),
                    save_dir: Some(save_dir),
                    referer: cmd.referer,
                    page_url: cmd.page_url,
                    cookies: merged_cookies,
                    user_agent: cmd.user_agent,
                    size: cmd.size,
                    mime: cmd.mime,
                    max_connections: Some(max_connections),
                    speed_limit_kbps: None,
                    start_immediately: Some(!cmd.later),
                    source_browser: Some("Browser".to_owned()),
                    category_id,
                    remember_dir: Some(false),
                }) {
                    self.emit(
                        "downloader:autoStarted",
                        &serde_json::json!({
                            "id": rec.id,
                            "fileName": rec.file_name,
                            "saveDir": rec.save_dir,
                        }),
                    );
                }
            } else {
                let handoff_id = self.handoff_seq.fetch_add(1, Ordering::SeqCst);
                let payload = BrowserHandoffPayload {
                    handoff_id,
                    url,
                    final_url: cmd.final_url,
                    file_name,
                    save_dir,
                    size: cmd.size,
                    mime: cmd.mime,
                    referer: cmd.referer,
                    page_url: cmd.page_url,
                    cookies: merged_cookies,
                    user_agent: cmd.user_agent,
                    max_connections,
                    category_id,
                    category_name,
                };
                {
                    let mut guard = self.inner.lock().unwrap();
                    guard.pending_handoffs.insert(handoff_id, payload.clone());
                }
                self.emit("downloader:browserHandoff", &payload);
            }

            if let Some(tx) = reply {
                let _ = tx.send("ok".to_owned());
            }
            return;
        }

        if let Some(tx) = reply {
            let _ = tx.send("ok".to_owned());
        }
    }

    fn start_monitor_thread(self: &Arc<Self>) {
        let mgr = Arc::clone(self);
        let _ = std::thread::Builder::new()
            .name("fuyu-downloader-monitor".into())
            .spawn(move || {
                let (lock, cvar) = &*mgr.notify_pair;
                while !mgr.shutdown.load(Ordering::Relaxed) {
                    let has_active = mgr.poll_active_tasks();
                    if has_active {
                        let mut woken = lock.lock().unwrap();
                        *woken = false;
                        let _ = cvar.wait_timeout(woken, Duration::from_millis(250));
                    } else {
                        // Zero-CPU idle sleep when no downloads are active.
                        let mut woken = lock.lock().unwrap();
                        while !*woken && !mgr.shutdown.load(Ordering::Relaxed) {
                            woken = cvar.wait(woken).unwrap();
                        }
                        *woken = false;
                    }
                }
            });
    }

    fn poll_active_tasks(&self) -> bool {
        let mut changed = false;
        let mut persist_needed = false;
        let mut finished_ids = Vec::new();
        let mut newly_completed: Vec<serde_json::Value> = Vec::new();
        let now = Instant::now();

        {
            let mut guard = self.inner.lock().unwrap();
            let active_ids: Vec<u64> = guard.active.keys().copied().collect();
            for id in active_ids {
                let snap = match guard.active.get(&id) {
                    Some(a) => a.download.snapshot(),
                    None => continue,
                };

                let mut speed_bps = 0u64;
                if let Some(active) = guard.active.get_mut(&id) {
                    let elapsed = now.duration_since(active.last_sample).as_secs_f64();
                    if elapsed >= 0.2 {
                        let delta = snap.downloaded.saturating_sub(active.last_bytes);
                        let instant_bps = delta as f64 / elapsed;
                        active.smoothed_bps = if active.smoothed_bps <= 0.1 {
                            instant_bps
                        } else {
                            active.smoothed_bps * 0.6 + instant_bps * 0.4
                        };
                        active.last_bytes = snap.downloaded;
                        active.last_sample = now;
                    }
                    speed_bps = active.smoothed_bps.max(0.0) as u64;
                }

                if let Some(task) = guard.store.tasks.iter_mut().find(|t| t.id == id) {
                    task.downloaded = snap.downloaded;
                    if let Some(sz) = snap.size {
                        task.size = Some(sz);
                    }
                    if let Some(ref f) = snap.file {
                        task.save_path = f.to_string_lossy().into_owned();
                        if let Some(fname) = f.file_name().and_then(|n| n.to_str()) {
                            task.file_name = fname.to_owned();
                        }
                    }
                    task.resumable = snap.resumable;
                    task.active_connections = snap.connections.len() as u32;
                    task.segments = snap
                        .segments
                        .iter()
                        .map(|s| SegmentSnapshot {
                            start: s.start,
                            cursor: s.cursor,
                            end: s.end,
                        })
                        .collect();
                    if !snap.events.is_empty() {
                        let start_idx = snap.events.len().saturating_sub(25);
                        task.events = snap.events[start_idx..]
                            .iter()
                            .map(|ev| TaskEventRecord {
                                seq: ev.seq,
                                time_ms: system_time_to_ms(ev.at),
                                text: ev.text.clone(),
                            })
                            .collect();
                    }

                    let next_status = match snap.state {
                        EngineState::Probing => TaskStatus::Probing,
                        EngineState::Downloading | EngineState::Completing | EngineState::Merging => {
                            TaskStatus::Downloading
                        }
                        EngineState::Verifying => TaskStatus::Verifying,
                        EngineState::Done => TaskStatus::Completed,
                        EngineState::Failed => TaskStatus::Failed,
                        EngineState::Stopping | EngineState::Cancelled => TaskStatus::Paused,
                    };

                    let prev_status = task.status;
                    if prev_status != next_status {
                        persist_needed = true;
                    }
                    task.status = next_status;

                    match next_status {
                        TaskStatus::Completed => {
                            task.speed_bps = 0;
                            task.eta_secs = Some(0);
                            task.active_connections = 0;
                            task.segments.clear();
                            task.error = None;
                            if task.completed_at_ms.is_none() {
                                task.completed_at_ms = Some(now_ms());
                            }
                            if prev_status != TaskStatus::Completed {
                                newly_completed.push(serde_json::json!({
                                    "id": task.id,
                                    "fileName": task.file_name,
                                    "saveDir": task.save_dir,
                                    "savePath": task.save_path,
                                    "url": task.url,
                                    "finalUrl": task.final_url,
                                    "pageUrl": task.page_url,
                                    "sourceBrowser": task.source_browser,
                                    "size": task.size,
                                    "completedAtMs": task.completed_at_ms,
                                }));
                            }
                            finished_ids.push(id);
                            persist_needed = true;
                        }
                        TaskStatus::Failed => {
                            task.speed_bps = 0;
                            task.eta_secs = None;
                            task.active_connections = 0;
                            task.error = snap.error.clone();
                            finished_ids.push(id);
                            persist_needed = true;
                        }
                        TaskStatus::Paused => {
                            task.speed_bps = 0;
                            task.eta_secs = None;
                            task.active_connections = 0;
                            finished_ids.push(id);
                            persist_needed = true;
                        }
                        _ => {
                            task.speed_bps = speed_bps;
                            task.eta_secs = match (task.size, speed_bps) {
                                (Some(total), spd) if spd > 0 && total >= task.downloaded => {
                                    Some((total - task.downloaded) / spd)
                                }
                                _ => None,
                            };
                        }
                    }
                    changed = true;
                }
            }

            for id in finished_ids {
                guard.active.remove(&id);
            }

            // Fill open concurrency slots with queued tasks.
            let max_concurrent = guard.store.settings.max_concurrent.max(1);
            if guard.active.len() < max_concurrent {
                let queued_ids: Vec<u64> = guard
                    .store
                    .tasks
                    .iter()
                    .filter(|t| t.status == TaskStatus::Queued)
                    .map(|t| t.id)
                    .take(max_concurrent - guard.active.len())
                    .collect();
                for qid in queued_ids {
                    if self.spawn_task_locked(&mut guard, qid).is_ok() {
                        changed = true;
                        persist_needed = true;
                    }
                }
            }

            if persist_needed {
                save_store(&guard.store);
            }
        }

        if changed {
            let snapshot = self.get_state();
            self.emit("downloader:stateChanged", &snapshot);
        }
        for payload in newly_completed {
            self.emit("downloader:taskCompleted", &payload);
        }

        let guard = self.inner.lock().unwrap();
        !guard.active.is_empty()
    }

    fn spawn_task_locked(&self, guard: &mut Inner, id: u64) -> Result<(), String> {
        let idx = guard
            .store
            .tasks
            .iter()
            .position(|t| t.id == id)
            .ok_or_else(|| format!("task {id} not found"))?;
        let task = guard.store.tasks[idx].clone();
        let settings = guard.store.settings.clone();

        let parsed_url =
            Url::parse(&task.url).map_err(|e| format!("invalid URL '{}': {e}", task.url))?;
        if !mdm_engine::supported(&parsed_url) {
            return Err(format!("unsupported URL scheme: {}", parsed_url.scheme()));
        }

        let save_dir = PathBuf::from(&task.save_dir);
        let _ = std::fs::create_dir_all(&save_dir);
        let target_path = if !task.save_path.is_empty() {
            PathBuf::from(&task.save_path)
        } else {
            save_dir.join(&task.file_name)
        };

        let headers = build_headers(&task);
        let opts = build_engine_options(&task, &settings);
        let state_file = mdm_engine::state::state_path(&target_path);

        let _enter = self.rt.enter();
        let download = if state_file.is_file() {
            match Download::resume(state_file, headers.clone(), opts.clone()) {
                Ok(dl) => dl,
                Err(_) => {
                    let req = Request {
                        url: parsed_url,
                        headers,
                        dest: Destination::Free(target_path.clone()),
                    };
                    Download::start(req, opts)
                }
            }
        } else {
            let req = Request {
                url: parsed_url,
                headers,
                dest: Destination::Free(target_path.clone()),
            };
            Download::start(req, opts)
        };

        let t_mut = &mut guard.store.tasks[idx];
        t_mut.status = TaskStatus::Probing;
        t_mut.error = None;
        t_mut.save_path = target_path.to_string_lossy().into_owned();

        guard.active.insert(
            id,
            ActiveTask {
                download,
                last_bytes: t_mut.downloaded,
                last_sample: Instant::now(),
                smoothed_bps: 0.0,
            },
        );
        Ok(())
    }

    pub fn get_state(&self) -> DownloaderStateSnapshot {
        let guard = self.inner.lock().unwrap();
        let mut total_speed_bps = 0u64;
        let mut active_count = 0usize;
        let mut queued_count = 0usize;
        let mut completed_count = 0usize;

        for t in &guard.store.tasks {
            match t.status {
                TaskStatus::Probing | TaskStatus::Downloading | TaskStatus::Verifying => {
                    active_count += 1;
                    total_speed_bps = total_speed_bps.saturating_add(t.speed_bps);
                }
                TaskStatus::Queued => queued_count += 1,
                TaskStatus::Completed => completed_count += 1,
                _ => {}
            }
        }

        DownloaderStateSnapshot {
            tasks: guard.store.tasks.clone(),
            total_speed_bps,
            active_count,
            queued_count,
            completed_count,
            settings: guard.store.settings.clone(),
        }
    }

    pub fn add_download(&self, req: AddDownloadRequest) -> Result<DownloadTaskRecord, String> {
        let parsed = Url::parse(req.url.trim())
            .map_err(|e| format!("invalid URL '{}': {e}", req.url))?;
        if !mdm_engine::supported(&parsed) {
            return Err(format!("unsupported protocol: {}", parsed.scheme()));
        }

        let record = {
            let mut guard = self.inner.lock().unwrap();
            let id = guard.store.next_id.max(1);
            guard.store.next_id = id + 1;

            let file_name = infer_file_name(parsed.as_str(), req.file_name.as_deref());
            let resolved = resolve_category_and_dir(
                &guard.store.settings,
                &file_name,
                req.category_id.as_deref(),
            );
            let explicit_save_dir = req.save_dir.filter(|s| !s.trim().is_empty());
            let should_remember = req.remember_dir.unwrap_or(true);
            let save_dir = match explicit_save_dir {
                Some(ref dir) => {
                    if should_remember {
                        remember_save_dir_for_file(
                            &mut guard.store.settings,
                            &file_name,
                            resolved.category_id.as_deref(),
                            dir,
                        );
                    }
                    dir.clone()
                }
                None => resolved.save_dir.clone(),
            };
            let save_path = Path::new(&save_dir)
                .join(&file_name)
                .to_string_lossy()
                .into_owned();
            let max_connections = req
                .max_connections
                .unwrap_or(guard.store.settings.max_connections)
                .clamp(1, 32);
            let start_now = req.start_immediately.unwrap_or(true);

            let task = DownloadTaskRecord {
                id,
                url: parsed.to_string(),
                final_url: req.final_url,
                file_name,
                save_dir,
                save_path,
                size: req.size,
                downloaded: 0,
                speed_bps: 0,
                eta_secs: None,
                status: if start_now {
                    TaskStatus::Queued
                } else {
                    TaskStatus::Paused
                },
                error: None,
                max_connections,
                active_connections: 0,
                resumable: None,
                speed_limit_kbps: req.speed_limit_kbps.unwrap_or(0),
                created_at_ms: now_ms(),
                completed_at_ms: None,
                referer: req.referer,
                page_url: req.page_url,
                user_agent: req.user_agent,
                cookies: req.cookies,
                mime: req.mime,
                source_browser: req.source_browser,
                category_id: resolved.category_id,
                category_name: resolved.category_name,
                segments: Vec::new(),
                events: Vec::new(),
            };

            guard.store.tasks.insert(0, task.clone());

            let max_concurrent = guard.store.settings.max_concurrent.max(1);
            if start_now && guard.active.len() < max_concurrent {
                if let Err(err) = self.spawn_task_locked(&mut guard, id) {
                    if let Some(t) = guard.store.tasks.iter_mut().find(|t| t.id == id) {
                        t.status = TaskStatus::Failed;
                        t.error = Some(err);
                    }
                }
            }

            save_store(&guard.store);
            guard
                .store
                .tasks
                .iter()
                .find(|t| t.id == id)
                .cloned()
                .unwrap_or(task)
        };

        self.wake_monitor();
        self.emit("downloader:stateChanged", &self.get_state());
        Ok(record)
    }

    pub fn confirm_handoff(
        &self,
        handoff_id: u64,
        file_name: Option<String>,
        save_dir: Option<String>,
        max_connections: Option<u32>,
        start_immediately: Option<bool>,
        category_id: Option<String>,
    ) -> Result<DownloadTaskRecord, String> {
        let payload = {
            let mut guard = self.inner.lock().unwrap();
            guard
                .pending_handoffs
                .remove(&handoff_id)
                .ok_or_else(|| format!("handoff {handoff_id} not found or already handled"))?
        };
        let user_changed_dir = save_dir
            .as_deref()
            .map(str::trim)
            .is_some_and(|d| !d.is_empty() && !d.eq_ignore_ascii_case(payload.save_dir.trim()));
        self.add_download(AddDownloadRequest {
            url: payload.url,
            final_url: payload.final_url,
            file_name: file_name.or(Some(payload.file_name)),
            save_dir: save_dir.or(Some(payload.save_dir)),
            referer: payload.referer,
            page_url: payload.page_url,
            cookies: payload.cookies,
            user_agent: payload.user_agent,
            size: payload.size,
            mime: payload.mime,
            max_connections: max_connections.or(Some(payload.max_connections)),
            speed_limit_kbps: None,
            start_immediately,
            source_browser: Some("Browser".to_owned()),
            category_id: category_id.or(payload.category_id),
            remember_dir: Some(user_changed_dir),
        })
    }

    pub fn resolve_category_for_file(&self, file_name: &str) -> CategoryResolution {
        let guard = self.inner.lock().unwrap();
        resolve_category_and_dir(&guard.store.settings, file_name, None)
    }

    pub fn dismiss_handoff(&self, handoff_id: u64) {
        let mut guard = self.inner.lock().unwrap();
        guard.pending_handoffs.remove(&handoff_id);
    }

    pub fn pause_download(&self, id: u64) -> Result<DownloadTaskRecord, String> {
        let record = {
            let mut guard = self.inner.lock().unwrap();
            if let Some(active) = guard.active.remove(&id) {
                active.download.cancel();
            }
            let task = guard
                .store
                .tasks
                .iter_mut()
                .find(|t| t.id == id)
                .ok_or_else(|| format!("task {id} not found"))?;
            if task.status != TaskStatus::Completed {
                task.status = TaskStatus::Paused;
                task.speed_bps = 0;
                task.eta_secs = None;
                task.active_connections = 0;
            }
            let cloned = task.clone();
            save_store(&guard.store);
            cloned
        };
        self.wake_monitor();
        self.emit("downloader:stateChanged", &self.get_state());
        Ok(record)
    }

    pub fn resume_download(&self, id: u64) -> Result<DownloadTaskRecord, String> {
        let record = {
            let mut guard = self.inner.lock().unwrap();
            let exists = guard.store.tasks.iter().any(|t| t.id == id);
            if !exists {
                return Err(format!("task {id} not found"));
            }
            if !guard.active.contains_key(&id) {
                if let Some(t) = guard.store.tasks.iter_mut().find(|t| t.id == id) {
                    if t.status != TaskStatus::Completed {
                        t.status = TaskStatus::Queued;
                        t.error = None;
                    }
                }
                let max_concurrent = guard.store.settings.max_concurrent.max(1);
                if guard.active.len() < max_concurrent {
                    if let Err(err) = self.spawn_task_locked(&mut guard, id) {
                        if let Some(t) = guard.store.tasks.iter_mut().find(|t| t.id == id) {
                            t.status = TaskStatus::Failed;
                            t.error = Some(err);
                        }
                    }
                }
                save_store(&guard.store);
            }
            guard
                .store
                .tasks
                .iter()
                .find(|t| t.id == id)
                .cloned()
                .ok_or_else(|| format!("task {id} not found"))?
        };
        self.wake_monitor();
        self.emit("downloader:stateChanged", &self.get_state());
        Ok(record)
    }

    pub fn remove_download(&self, id: u64, delete_file: bool) -> Result<(), String> {
        let removed_path = {
            let mut guard = self.inner.lock().unwrap();
            if let Some(active) = guard.active.remove(&id) {
                active.download.cancel();
            }
            let pos = guard
                .store
                .tasks
                .iter()
                .position(|t| t.id == id)
                .ok_or_else(|| format!("task {id} not found"))?;
            let task = guard.store.tasks.remove(pos);
            save_store(&guard.store);
            task.save_path
        };

        if delete_file && !removed_path.is_empty() {
            let path = PathBuf::from(&removed_path);
            let _ = std::fs::remove_file(&path);
            let state_file = mdm_engine::state::state_path(&path);
            let _ = std::fs::remove_file(&state_file);
        }

        self.wake_monitor();
        self.emit("downloader:stateChanged", &self.get_state());
        Ok(())
    }

    pub fn set_task_speed_limit(&self, id: u64, limit_kbps: u64) -> Result<(), String> {
        {
            let mut guard = self.inner.lock().unwrap();
            let global_kbps = guard.store.settings.global_speed_limit_kbps;
            let task = guard
                .store
                .tasks
                .iter_mut()
                .find(|t| t.id == id)
                .ok_or_else(|| format!("task {id} not found"))?;
            task.speed_limit_kbps = limit_kbps;
            let effective = if limit_kbps > 0 {
                Some(limit_kbps.saturating_mul(1024))
            } else if global_kbps > 0 {
                Some(global_kbps.saturating_mul(1024))
            } else {
                None
            };
            if let Some(active) = guard.active.get(&id) {
                active.download.set_speed_limit(effective);
            }
            save_store(&guard.store);
        }
        self.emit("downloader:stateChanged", &self.get_state());
        Ok(())
    }

    pub fn update_settings(&self, patch: serde_json::Value) -> Result<DownloaderSettings, String> {
        let updated = {
            let mut guard = self.inner.lock().unwrap();
            let mut current = serde_json::to_value(&guard.store.settings)
                .map_err(|e| format!("failed to serialize settings: {e}"))?;
            if let (Some(base), Some(obj)) = (current.as_object_mut(), patch.as_object()) {
                for (k, v) in obj {
                    base.insert(k.clone(), v.clone());
                }
            }
            let next: DownloaderSettings = serde_json::from_value(current)
                .map_err(|e| format!("invalid settings payload: {e}"))?;
            guard.store.settings = next.clone();

            // Apply updated global speed limit to running tasks without per-task override.
            let global_bps = if next.global_speed_limit_kbps > 0 {
                Some(next.global_speed_limit_kbps.saturating_mul(1024))
            } else {
                None
            };
            let task_limits: HashMap<u64, u64> = guard
                .store
                .tasks
                .iter()
                .map(|t| (t.id, t.speed_limit_kbps))
                .collect();
            for (tid, active) in &guard.active {
                let per_task = task_limits.get(tid).copied().unwrap_or(0);
                if per_task == 0 {
                    active.download.set_speed_limit(global_bps);
                }
            }

            save_store(&guard.store);
            next
        };
        self.emit("downloader:stateChanged", &self.get_state());
        Ok(updated)
    }

    pub fn browser_status(&self) -> BrowserIntegrationStatus {
        let guard = self.inner.lock().unwrap();
        browser::get_browser_status(guard.host_exe.as_deref(), guard.ipc_listening)
    }

    pub fn browser_register(&self) -> Result<BrowserIntegrationStatus, String> {
        let host_exe = self.inner.lock().unwrap().host_exe.clone();
        browser::run_nmhost_command(host_exe.as_deref(), "--register")?;
        Ok(self.browser_status())
    }

    pub fn browser_unregister(&self) -> Result<BrowserIntegrationStatus, String> {
        let host_exe = self.inner.lock().unwrap().host_exe.clone();
        browser::run_nmhost_command(host_exe.as_deref(), "--unregister")?;
        Ok(self.browser_status())
    }

    pub fn browser_repair(&self) -> Result<BrowserIntegrationStatus, String> {
        let host_exe = self.inner.lock().unwrap().host_exe.clone();
        browser::run_nmhost_command(host_exe.as_deref(), "--repair")?;
        Ok(self.browser_status())
    }

    pub fn probe_url(
        &self,
        url_str: &str,
        referer: Option<String>,
        cookies: Option<String>,
        user_agent: Option<String>,
    ) -> Result<ProbeResult, String> {
        let parsed = Url::parse(url_str.trim())
            .map_err(|e| format!("invalid URL '{url_str}': {e}"))?;
        if !mdm_engine::supported(&parsed) {
            return Err(format!("unsupported protocol: {}", parsed.scheme()));
        }

        let mut headers = HeaderMap::new();
        if let Some(ref r) = referer {
            if let Ok(val) = HeaderValue::from_str(r) {
                headers.insert(REFERER, val);
            }
        }
        if let Some(ref c) = cookies {
            if let Ok(val) = HeaderValue::from_str(c) {
                headers.insert(COOKIE, val);
            }
        }
        let mut opts = Options::default();
        opts.proxy = mdm_engine::Proxy::System;
        if let Some(ref ua) = user_agent {
            if !ua.trim().is_empty() {
                opts.user_agent = ua.clone();
                opts.automatic_agent = false;
                if let Ok(val) = HeaderValue::from_str(ua) {
                    headers.insert(USER_AGENT, val);
                }
            }
        }

        let probed = self.rt.block_on(async {
            tokio::time::timeout(
                Duration::from_secs(12),
                mdm_engine::download::probe(parsed.clone(), headers, &opts),
            )
            .await
            .map_err(|_| "probe timed out after 12s".to_owned())?
            .map_err(|e| format!("probe failed: {e}"))
        })?;

        Ok(ProbeResult {
            url: parsed.to_string(),
            final_url: probed.final_url.to_string(),
            file_name: sanitize_file_name(&probed.file_name),
            size: probed.size,
            web_page: probed.web_page,
        })
    }

    pub fn clear_completed(&self) -> usize {
        let removed = {
            let mut guard = self.inner.lock().unwrap();
            let before = guard.store.tasks.len();
            guard
                .store
                .tasks
                .retain(|t| t.status != TaskStatus::Completed);
            let count = before.saturating_sub(guard.store.tasks.len());
            if count > 0 {
                save_store(&guard.store);
            }
            count
        };
        if removed > 0 {
            self.emit("downloader:stateChanged", &self.get_state());
        }
        removed
    }

    pub fn refresh_url(
        &self,
        id: u64,
        new_url: &str,
        auto_resume: bool,
    ) -> Result<DownloadTaskRecord, String> {
        let parsed = Url::parse(new_url.trim())
            .map_err(|e| format!("invalid URL '{new_url}': {e}"))?;
        if !mdm_engine::supported(&parsed) {
            return Err(format!("unsupported protocol: {}", parsed.scheme()));
        }

        let record = {
            let mut guard = self.inner.lock().unwrap();
            if let Some(active) = guard.active.remove(&id) {
                active.download.cancel();
            }
            let task = guard
                .store
                .tasks
                .iter_mut()
                .find(|t| t.id == id)
                .ok_or_else(|| format!("task {id} not found"))?;
            task.url = parsed.to_string();
            task.final_url = None;
            task.error = None;
            if task.status != TaskStatus::Completed {
                task.status = if auto_resume {
                    TaskStatus::Queued
                } else {
                    TaskStatus::Paused
                };
            }
            if auto_resume && task.status == TaskStatus::Queued {
                let max_concurrent = guard.store.settings.max_concurrent.max(1);
                if guard.active.len() < max_concurrent {
                    if let Err(err) = self.spawn_task_locked(&mut guard, id) {
                        if let Some(t) = guard.store.tasks.iter_mut().find(|t| t.id == id) {
                            t.status = TaskStatus::Failed;
                            t.error = Some(err);
                        }
                    }
                }
            }
            save_store(&guard.store);
            guard
                .store
                .tasks
                .iter()
                .find(|t| t.id == id)
                .cloned()
                .ok_or_else(|| format!("task {id} not found"))?
        };
        self.wake_monitor();
        self.emit("downloader:stateChanged", &self.get_state());
        Ok(record)
    }

    pub fn compute_checksum(&self, id: u64) -> Result<ChecksumResult, String> {
        let save_path = {
            let guard = self.inner.lock().unwrap();
            guard
                .store
                .tasks
                .iter()
                .find(|t| t.id == id)
                .map(|t| t.save_path.clone())
                .ok_or_else(|| format!("task {id} not found"))?
        };
        let path = PathBuf::from(&save_path);
        let meta = std::fs::metadata(&path)
            .map_err(|e| format!("cannot read file '{}': {e}", path.display()))?;
        let md5 = verify_digest(&path, VerifyAlgo::Md5)
            .map_err(|e| format!("MD5 computation failed: {e}"))?;
        let sha1 = verify_digest(&path, VerifyAlgo::Sha1)
            .map_err(|e| format!("SHA-1 computation failed: {e}"))?;
        let sha256 = verify_digest(&path, VerifyAlgo::Sha256)
            .map_err(|e| format!("SHA-256 computation failed: {e}"))?;
        Ok(ChecksumResult {
            md5: bytes_to_hex(&md5),
            sha1: bytes_to_hex(&sha1),
            sha256: bytes_to_hex(&sha256),
            bytes: meta.len(),
        })
    }
}
