// ─────────────────────────────────────────────────────────────────────────────
// runtime.rs — Tools3000_NativeUi.dll 统一 Slint 运行时（SearchWindow + TrayWindow）
// ─────────────────────────────────────────────────────────────────────────────

mod generated {
    slint::include_modules!();
}

use crate::calculator::evaluate_search_calculator;
use crate::font_loader;
use crate::i18n::LocaleBundle;
use crate::locksmith;
use crate::protocol::{
    AppearancePayload, LocksmithShowPayload, SearchResultItemDto, SearchResultsPayload,
    SearchShowPayload, SearchStatePayload, TranslateStatePayload, TrayShowPayload,
    TrayStatePayload,
};
use crate::win32_host::{
    apply_universal_rounded_corners, apply_window_chrome, attach_window_subclass,
    begin_window_drag_move, begin_window_drag_resize, compute_tray_placement, extract_win32_hwnd,
    force_full_repaint, get_window_rect_physical, hide_hwnd, is_window_foreground,
    is_window_maximized, is_window_minimized, is_window_visible, minimize_hwnd,
    reset_tray_click_latch, set_maximized_hwnd, set_topmost_hwnd, set_window_rect_physical,
    should_dismiss_tray, show_and_focus_hwnd, window_dpi, Win32LocalEvent, WindowRole,
};

use generated::{
    FileLocksmithPopupWindow, LockProcessRowView, LocksmithI18n, QuickTranslatePopupWindow,
    SearchHistoryItemView, SearchI18n, SearchPopupWindow, SearchResultRowView, ThemeTokens,
    TranslateI18n, TranslateLangOption, TrayI18n, TrayModuleItemView, TrayPinGroupItemView,
    TrayPopupWindow,
};
use serde_json::json;
use slint::winit_030::winit::dpi::{LogicalSize, PhysicalPosition};
use slint::winit_030::winit::platform::windows::EventLoopBuilderExtWindows;
use slint::winit_030::WinitWindowAccessor;
use slint::{
    Color, ComponentHandle, Model, ModelNotify, ModelRc, ModelTracker, SharedString, Timer,
    TimerMode, VecModel,
};
use std::any::Any;
use std::cell::{Cell, RefCell};
use std::ffi::CString;
use std::path::PathBuf;
use std::rc::Rc;
use std::sync::atomic::{AtomicBool, AtomicIsize, Ordering};
use std::sync::{mpsc, Condvar, Mutex, OnceLock};
use std::thread::{self, JoinHandle};
use std::time::{Duration, Instant};
use windows::Win32::Foundation::HWND;

pub type NativeActionCallbackFn =
    unsafe extern "C" fn(*mut std::ffi::c_void, *const std::ffi::c_char);

struct CallbackHolder {
    func: NativeActionCallbackFn,
    user_data: usize,
}
unsafe impl Send for CallbackHolder {}
unsafe impl Sync for CallbackHolder {}

impl CallbackHolder {
    fn emit(&self, json_str: &str) {
        if let Ok(cstr) = CString::new(json_str) {
            unsafe {
                (self.func)(self.user_data as *mut std::ffi::c_void, cstr.as_ptr());
            }
        }
    }
}

static RUNTIME_STARTED: AtomicBool = AtomicBool::new(false);
static RUNTIME_SHUTTING_DOWN: AtomicBool = AtomicBool::new(false);
static SEARCH_HWND: AtomicIsize = AtomicIsize::new(0);
static TRAY_HWND: AtomicIsize = AtomicIsize::new(0);
static TRANSLATE_HWND: AtomicIsize = AtomicIsize::new(0);
static SEARCH_VISIBLE: AtomicBool = AtomicBool::new(false);
static TRAY_VISIBLE: AtomicBool = AtomicBool::new(false);
static TRANSLATE_VISIBLE: AtomicBool = AtomicBool::new(false);
static TRANSLATE_PINNED: AtomicBool = AtomicBool::new(false);
static SEARCH_MAXIMIZED: AtomicBool = AtomicBool::new(false);
static SEARCH_PINNED: AtomicBool = AtomicBool::new(false);

fn global_callback() -> &'static Mutex<Option<CallbackHolder>> {
    static CB: OnceLock<Mutex<Option<CallbackHolder>>> = OnceLock::new();
    CB.get_or_init(|| Mutex::new(None))
}

fn emit_action(val: serde_json::Value) {
    let text = val.to_string();
    if let Ok(guard) = global_callback().lock() {
        if let Some(cb) = guard.as_ref() {
            cb.emit(&text);
        }
    }
}

struct FontPrefetchSlot {
    done: bool,
    consumed: bool,
    sfnt: Option<Vec<u8>>,
}

fn font_prefetch_gate() -> &'static (Mutex<FontPrefetchSlot>, Condvar) {
    static GATE: OnceLock<(Mutex<FontPrefetchSlot>, Condvar)> = OnceLock::new();
    GATE.get_or_init(|| {
        (
            Mutex::new(FontPrefetchSlot {
                done: false,
                consumed: false,
                sfnt: None,
            }),
            Condvar::new(),
        )
    })
}

fn try_register_prefetched_font(wait_budget: Duration) {
    if font_loader::cached_noto_sc_family().is_some() {
        return;
    }
    let (lock, cv) = font_prefetch_gate();
    let Ok(mut guard) = lock.lock() else {
        return;
    };
    if guard.consumed {
        return;
    }
    if !guard.done && !wait_budget.is_zero() {
        let deadline = Instant::now() + wait_budget;
        while !guard.done {
            let now = Instant::now();
            if now >= deadline {
                return;
            }
            match cv.wait_timeout(guard, deadline.saturating_duration_since(now)) {
                Ok((g, _)) => guard = g,
                Err(_) => return,
            }
        }
    }
    if !guard.done || guard.consumed {
        return;
    }
    guard.consumed = true;
    let sfnt = guard.sfnt.take();
    drop(guard);
    let _ = font_loader::register_decoded_noto_sc_sfnt(sfnt);
}

enum RuntimeCmd {
    SetAppearance(AppearancePayload),
    SearchShow(SearchShowPayload),
    SearchHide,
    SearchMinimize,
    SearchSetMaximized(bool),
    SearchSetPinned(bool),
    SearchSetResults(SearchResultsPayload),
    SearchSetState(SearchStatePayload),
    SearchFocusInput,
    SearchShowToast(String),
    TrayShow(TrayShowPayload),
    TrayHide,
    TraySetState(TrayStatePayload),
    TranslatePresent(TranslateStatePayload),
    TranslateHide,
    Shutdown,
}

fn cmd_tx() -> &'static Mutex<Option<mpsc::Sender<RuntimeCmd>>> {
    static TX: OnceLock<Mutex<Option<mpsc::Sender<RuntimeCmd>>>> = OnceLock::new();
    TX.get_or_init(|| Mutex::new(None))
}

fn thread_handle() -> &'static Mutex<Option<JoinHandle<()>>> {
    static TH: OnceLock<Mutex<Option<JoinHandle<()>>>> = OnceLock::new();
    TH.get_or_init(|| Mutex::new(None))
}

fn send_cmd(cmd: RuntimeCmd) -> bool {
    if !RUNTIME_STARTED.load(Ordering::Acquire) || RUNTIME_SHUTTING_DOWN.load(Ordering::Acquire) {
        return false;
    }
    if let Ok(guard) = cmd_tx().lock() {
        if let Some(tx) = guard.as_ref() {
            if tx.send(cmd).is_ok() {
                let _ = slint::invoke_from_event_loop(|| {});
                return true;
            }
        }
    }
    false
}

// ── 虚拟滚动 SearchResultModel（支持 10,000+ 行 0 卡顿） ─────────────────────

struct SearchResultModel {
    items: RefCell<Vec<SearchResultItemDto>>,
    selected: Cell<usize>,
    notify: ModelNotify,
}

impl SearchResultModel {
    fn new() -> Self {
        Self {
            items: RefCell::new(Vec::new()),
            selected: Cell::new(0),
            notify: ModelNotify::default(),
        }
    }

    fn replace_all(&self, next: Vec<SearchResultItemDto>) {
        let old_len = self.items.borrow().len();
        let new_len = next.len();
        *self.items.borrow_mut() = next;
        self.selected.set(0);
        if old_len > 0 {
            self.notify.row_removed(0, old_len);
        }
        if new_len > 0 {
            self.notify.row_added(0, new_len);
        }
    }

    fn len(&self) -> usize {
        self.items.borrow().len()
    }

    fn selected_index(&self) -> usize {
        self.selected.get()
    }

    fn set_selected(&self, idx: usize) {
        let count = self.items.borrow().len();
        if count == 0 {
            self.selected.set(0);
            return;
        }
        let clamped = idx.min(count - 1);
        let prev = self.selected.replace(clamped);
        if prev != clamped {
            if prev < count {
                self.notify.row_changed(prev);
            }
            self.notify.row_changed(clamped);
        }
    }

    fn get_item(&self, idx: usize) -> Option<SearchResultItemDto> {
        self.items.borrow().get(idx).cloned()
    }
}

fn classify_icon_kind(item: &SearchResultItemDto) -> &'static str {
    if item.is_directory || item.result_type == "folder" {
        return "folder";
    }
    match item.result_type.as_str() {
        "app" => return "app",
        "bookmark" => return "bookmark",
        "command" => return "command",
        _ => {}
    }
    let ext = if !item.ext.is_empty() {
        item.ext.trim_start_matches('.').to_ascii_lowercase()
    } else {
        item.name
            .rsplit_once('.')
            .map(|(_, e)| e.to_ascii_lowercase())
            .unwrap_or_default()
    };
    match ext.as_str() {
        "png" | "jpg" | "jpeg" | "webp" | "gif" | "bmp" | "svg" | "ico" | "avif" | "heic"
        | "psd" => "image",
        "mp4" | "mkv" | "mov" | "avi" | "webm" | "flv" | "m2ts" | "wmv" => "video",
        "mp3" | "flac" | "wav" | "aac" | "m4a" | "ogg" | "opus" | "wma" => "audio",
        "zip" | "rar" | "7z" | "tar" | "gz" | "zst" | "iso" | "cab" => "archive",
        "rs" | "cpp" | "cc" | "c" | "h" | "hpp" | "ts" | "tsx" | "js" | "jsx" | "py" | "go"
        | "java" | "cs" | "json" | "yaml" | "yml" | "toml" | "xml" | "html" | "css" | "sql"
        | "ps1" | "sh" | "bat" | "slint" => "code",
        "pdf" | "doc" | "docx" | "xls" | "xlsx" | "ppt" | "pptx" | "txt" | "md" | "csv" | "log"
        | "rtf" | "wps" => "doc",
        "exe" | "lnk" | "msi" | "appref-ms" => "app",
        _ => "file",
    }
}

impl Model for SearchResultModel {
    type Data = SearchResultRowView;

    fn row_count(&self) -> usize {
        self.items.borrow().len()
    }

    fn row_data(&self, row: usize) -> Option<Self::Data> {
        let borrow = self.items.borrow();
        let item = borrow.get(row)?;
        let selected = row == self.selected.get();
        let dir = if !item.directory.is_empty() {
            item.directory.clone()
        } else if let Some((parent, _)) = item.path.rsplit_once(['\\', '/']) {
            parent.to_string()
        } else {
            String::new()
        };
        Some(SearchResultRowView {
            index: row as i32,
            name: SharedString::from(item.name.as_str()),
            path: SharedString::from(item.path.as_str()),
            directory: SharedString::from(dir.as_str()),
            size_text: SharedString::from(item.size_text.as_str()),
            modified_text: SharedString::from(item.modified_text.as_str()),
            snippet: SharedString::from(item.snippet.as_str()),
            icon_kind: SharedString::from(classify_icon_kind(item)),
            is_directory: item.is_directory,
            selected,
        })
    }

    fn model_tracker(&self) -> &dyn ModelTracker {
        &self.notify
    }

    fn as_any(&self) -> &dyn Any {
        self
    }
}

fn parse_hex_color(hex: &str, fallback: Color) -> Color {
    let s = hex.trim().trim_start_matches('#');
    if s.len() == 6 && s.is_ascii() {
        if let (Ok(r), Ok(g), Ok(b)) = (
            u8::from_str_radix(&s[0..2], 16),
            u8::from_str_radix(&s[2..4], 16),
            u8::from_str_radix(&s[4..6], 16),
        ) {
            return Color::from_rgb_u8(r, g, b);
        }
    }
    fallback
}

/// 1:1 对齐 clipboard_ui 与 Web index.css 的 7 套强调色（含浅色模式压暗）及自定义 HEX 兜底
fn resolve_accent_color(accent_id: &str, accent_hex: &str, dark: bool) -> Color {
    let fallback = if dark {
        Color::from_rgb_u8(0x3b, 0x82, 0xf6)
    } else {
        Color::from_rgb_u8(0x25, 0x63, 0xeb)
    };
    match accent_id.trim().to_ascii_lowercase().as_str() {
        "violet" => {
            if dark { Color::from_rgb_u8(0x8b, 0x5c, 0xf6) } else { Color::from_rgb_u8(0x7c, 0x3a, 0xed) }
        }
        "cyan" => {
            if dark { Color::from_rgb_u8(0x06, 0xb6, 0xd4) } else { Color::from_rgb_u8(0x08, 0x91, 0xb2) }
        }
        "amber" => {
            if dark { Color::from_rgb_u8(0xf5, 0x9e, 0x0b) } else { Color::from_rgb_u8(0xd9, 0x77, 0x06) }
        }
        "mint" | "emerald" => {
            if dark { Color::from_rgb_u8(0x10, 0xb9, 0x81) } else { Color::from_rgb_u8(0x05, 0x96, 0x69) }
        }
        "coral" | "rose" => {
            if dark { Color::from_rgb_u8(0xf4, 0x3f, 0x5e) } else { Color::from_rgb_u8(0xe1, 0x1d, 0x48) }
        }
        "fuyukawa" => {
            if dark { Color::from_rgb_u8(0xf2, 0x94, 0xb4) } else { Color::from_rgb_u8(0xe8, 0x82, 0xa6) }
        }
        "blue" => fallback,
        _ => parse_hex_color(accent_hex, fallback),
    }
}

fn folder_scope_label(path: &str) -> String {
    let trimmed = path.trim().trim_end_matches(['\\', '/']);
    if trimmed.is_empty() {
        return String::new();
    }
    if let Some((_, leaf)) = trimmed.rsplit_once(['\\', '/']) {
        if !leaf.is_empty() {
            return leaf.to_string();
        }
    }
    trimmed.to_string()
}

// ── UI 线程状态机 ────────────────────────────────────────────────────────────

struct UiThreadState {
    appearance: AppearancePayload,
    locale: LocaleBundle,
    search_win: Option<SearchPopupWindow>,
    search_model: Rc<SearchResultModel>,
    search_toast_timer: Timer,
    tray_win: Option<TrayPopupWindow>,
    tray_last_anchor: Option<TrayShowPayload>,
    tray_last_state: TrayStatePayload,
    tray_autohide_timer: Timer,
    translate_win: Option<QuickTranslatePopupWindow>,
    translate_copy_timer: Timer,
}

impl UiThreadState {
    fn new() -> Self {
        Self {
            appearance: AppearancePayload::default(),
            locale: LocaleBundle::default(),
            search_win: None,
            search_model: Rc::new(SearchResultModel::new()),
            search_toast_timer: Timer::default(),
            tray_win: None,
            tray_last_anchor: None,
            tray_last_state: TrayStatePayload::default(),
            tray_autohide_timer: Timer::default(),
            translate_win: None,
            translate_copy_timer: Timer::default(),
        }
    }

    fn apply_theme_to_window<W>(&self, win: &W)
    where
        W: ComponentHandle,
        for<'a> ThemeTokens<'a>: slint::Global<'a, W>,
    {
        let tokens = win.global::<ThemeTokens>();
        tokens.invoke_sync_palette(self.appearance.dark);
        let is_fuyukawa = self.appearance.accent_id.eq_ignore_ascii_case("fuyukawa");
        let accent = resolve_accent_color(
            &self.appearance.accent_id,
            &self.appearance.accent_hex,
            self.appearance.dark,
        );
        tokens.set_accent(accent);
        tokens.set_is_fuyukawa(is_fuyukawa);
        tokens.set_is_rtl(self.locale.is_rtl);
        let family = self
            .locale
            .lang
            .primary_font_family(font_loader::cached_noto_sc_family());
        tokens.set_font_family(SharedString::from(family));
    }

    fn apply_search_i18n(&self, win: &SearchPopupWindow) {
        let tr = win.global::<SearchI18n>();
        let l = &self.locale;
        let zh = matches!(
            self.locale.lang,
            crate::i18n::NativeLanguage::ZhCN | crate::i18n::NativeLanguage::ZhTW
        );
        tr.set_placeholder(SharedString::from(if zh {
            "支持拼音、*.txt、ext:png、content:搜全文"
        } else {
            "Pinyin, *.txt, ext:png, content:full-text"
        }));
        tr.set_col_name(SharedString::from(l.tr("search.colName", "Name")));
        tr.set_col_directory(SharedString::from(l.tr("search.colDirectory", "Directory")));
        tr.set_col_size(SharedString::from(l.tr("search.colSize", "Size")));
        tr.set_col_modified(SharedString::from(l.tr("search.colModified", "Modified")));
        tr.set_cat_all(SharedString::from(l.tr("search.catAll", "All")));
        tr.set_cat_apps(SharedString::from(l.tr("search.catApps", "Apps")));
        tr.set_cat_bookmarks(SharedString::from(l.tr("search.catBookmarks", "Bookmarks")));
        tr.set_cat_content(SharedString::from(l.tr("search.catContent", "Content")));
        tr.set_cat_docs(SharedString::from(l.tr("search.catDocs", "Documents")));
        tr.set_cat_images(SharedString::from(l.tr("search.catImages", "Images")));
        tr.set_cat_videos(SharedString::from(l.tr("search.catVideos", "Videos")));
        tr.set_cat_audio(SharedString::from(l.tr("search.catAudio", "Audio")));
        tr.set_cat_archives(SharedString::from(l.tr("search.catArchives", "Archives")));
        tr.set_cat_code(SharedString::from(l.tr("search.catCode", "Code")));
        tr.set_cat_folders(SharedString::from(l.tr("search.catFolders", "Folders")));
        tr.set_empty_title(SharedString::from(l.tr(
            "search.emptyHintTitle",
            if zh { "输入关键词，毫秒级检索全盘文件与内容" } else { "Type to search instantly across your PC" },
        )));
        tr.set_empty_sub(SharedString::from(l.tr(
            "search.emptyHintDesc",
            if zh { "支持拼音首字母、通配符 (*.pdf)、content:全文、app: 应用与 b: 书签" } else { "Supports Pinyin initials, wildcards (*.pdf), content:keyword, app: and b:" },
        )));
        tr.set_no_results(SharedString::from(l.tr(
            "search.noResults",
            if zh { "未找到匹配的结果" } else { "No matching results found" },
        )));
        tr.set_loading_text(SharedString::from(l.tr("search.searching", "Searching...")));
        tr.set_service_starting(SharedString::from(l.tr("search.serviceConnectingStatus", "Connecting to Index Service...")));
        tr.set_ctx_open(SharedString::from(l.tr("search.ctxOpen", "Open")));
        tr.set_ctx_open_folder(SharedString::from(l.tr("search.ctxOpenFolder", "Open Containing Folder")));
        tr.set_ctx_open_admin(SharedString::from(l.tr("search.ctxOpenAsAdmin", "Run as Administrator")));
        tr.set_ctx_copy_file(SharedString::from(l.tr("search.ctxCopyFile", "Copy File")));
        tr.set_ctx_copy_path(SharedString::from(l.tr("search.ctxCopyPath", "Copy Path")));
        tr.set_ctx_quicklook(SharedString::from(l.tr("search.ctxQuickLook", "QuickLook Preview")));
        tr.set_ctx_delete(SharedString::from(l.tr("search.ctxDelete", "Move to Recycle Bin")));
        tr.set_hint_open(SharedString::from(l.tr("search.hintOpen", if zh { "打开" } else { "Open" })));
        tr.set_hint_folder(SharedString::from(l.tr("search.hintFolder", if zh { "目录" } else { "Folder" })));
        tr.set_hint_close(SharedString::from(l.tr("search.hintClose", if zh { "关闭" } else { "Close" })));
        tr.set_live_refresh(SharedString::from(l.tr("search.liveRefreshShort", if zh { "实时" } else { "Live" })));
        tr.set_rebuild_index(SharedString::from(l.tr("search.rebuildIndex", if zh { "重建索引" } else { "Rebuild" })));
        tr.set_syntax_title(SharedString::from(l.tr("search.syntaxGuideTitle", "Search Syntax Reference")));
        tr.set_view_settings_title(SharedString::from(l.tr("search.densityLabel", "Display Density")));
        tr.set_density_compact(SharedString::from(l.tr("search.densityCompact", "Compact")));
        tr.set_density_standard(SharedString::from(l.tr("search.densityStandard", "Standard")));
        tr.set_density_comfortable(SharedString::from(l.tr("search.densityComfortable", "Comfortable")));
        tr.set_history_empty(SharedString::from(l.tr("search.historyEmpty", "No recent searches")));
        tr.set_history_clear(SharedString::from(l.tr("search.historyClearAll", "Clear All")));
    }

    fn apply_tray_i18n(&self, win: &TrayPopupWindow) {
        let tr = win.global::<TrayI18n>();
        let l = &self.locale;
        tr.set_brand_name(SharedString::from(l.tr("tray.brandName", "FuyuKit")));
        tr.set_settings(SharedString::from(l.tr("tray.settings", "Preferences")));
        tr.set_capture(SharedString::from(l.tr("tray.capture", "Capture Area")));
        tr.set_recording(SharedString::from(l.tr("tray.recording", "Record Screen")));
        tr.set_pin_paste(SharedString::from(l.tr("tray.pinPaste", "Paste as Pin")));
        tr.set_search(SharedString::from(l.tr("tray.search", "Search Files")));
        tr.set_clipboard(SharedString::from(l.tr("tray.clipboard", "Clipboard History")));
        tr.set_emergency_flush(SharedString::from(l.tr("tray.emergencyFlush", "Release Stuck Keys")));
        tr.set_pin_groups(SharedString::from(l.tr("tray.pinGroups", "Pin Groups")));
        tr.set_pin_empty_hint(SharedString::from(l.tr("tray.pinEmptyHint", "No active pins yet")));
        tr.set_pin_toggle_hide(SharedString::from(l.tr("tray.pinHideAll", "Hide All")));
        tr.set_pin_toggle_show(SharedString::from(l.tr("tray.pinShowAll", "Show All")));
        tr.set_pin_close_all(SharedString::from(l.tr("tray.pinCloseAll", "Close All")));
        tr.set_restart_to_apply(SharedString::from(l.tr("tray.restartToApply", "Plugin settings updated")));
        tr.set_restart_now(SharedString::from(l.tr("tray.restartNow", "Restart")));
        tr.set_admin_active(SharedString::from(l.tr("tray.adminActive", "Administrator Mode")));
        tr.set_restart_elevated(SharedString::from(l.tr("tray.restartElevated", "Run as Administrator")));
        tr.set_elevating(SharedString::from(l.tr("tray.elevating", "Switching privilege...")));
        tr.set_admin_badge(SharedString::from(l.tr("tray.adminBadge", "Admin")));
        tr.set_standard_badge(SharedString::from(l.tr("tray.standardBadge", "Standard")));
        tr.set_exit(SharedString::from(l.tr("tray.exit", "Quit")));
        tr.set_update_view_changelog(SharedString::from(l.tr("about.viewChangelogShort", "View release notes")));
        tr.set_update_download(SharedString::from(l.tr("about.downloadShort", "Download")));
        tr.set_update_install(SharedString::from(l.tr("about.installNowShort", "Install")));
    }

    fn ensure_search_window(&mut self) -> Option<SearchPopupWindow> {
        if let Some(w) = &self.search_win {
            return Some(w.clone_strong());
        }
        try_register_prefetched_font(Duration::from_millis(120));
        let win = SearchPopupWindow::new().ok()?;
        self.apply_theme_to_window(&win);
        self.apply_search_i18n(&win);
        win.set_results(ModelRc::from(self.search_model.clone()));

        let model_rc = self.search_model.clone();
        let weak_for_edit = win.as_weak();
        win.on_query_edited(move |text| {
            let q = text.to_string();
            if let Some(w) = weak_for_edit.upgrade() {
                if let Some(calc) = evaluate_search_calculator(&q) {
                    w.set_calc_visible(true);
                    w.set_calc_expression(SharedString::from(calc.expression));
                    w.set_calc_result(SharedString::from(calc.formatted));
                } else {
                    w.set_calc_visible(false);
                }
            }
            emit_action(json!({ "target": "search", "type": "queryChanged", "query": q }));
        });

        let weak_cat = win.as_weak();
        win.on_select_category(move |cat| {
            if let Some(w) = weak_cat.upgrade() {
                w.set_active_category(cat.clone());
            }
            emit_action(json!({ "target": "search", "type": "categoryChanged", "category": cat.as_str() }));
        });

        let weak_scope = win.as_weak();
        win.on_clear_folder_scope(move || {
            if let Some(w) = weak_scope.upgrade() {
                w.set_folder_scope_path(SharedString::default());
                w.set_folder_scope_label(SharedString::default());
            }
            emit_action(json!({ "target": "search", "type": "clearFolderScope" }));
        });

        let weak_sort = win.as_weak();
        win.on_toggle_sort(move |field| {
            if let Some(w) = weak_sort.upgrade() {
                let same = w.get_sort_field() == field;
                let next_desc = if same { !w.get_sort_desc() } else { false };
                w.set_sort_field(field.clone());
                w.set_sort_desc(next_desc);
                emit_action(json!({
                    "target": "search",
                    "type": "sortChanged",
                    "field": field.as_str(),
                    "desc": next_desc
                }));
            }
        });

        let m_sel = model_rc.clone();
        let weak_sel = win.as_weak();
        win.on_select_row(move |idx| {
            if idx >= 0 {
                m_sel.set_selected(idx as usize);
                if let Some(w) = weak_sel.upgrade() {
                    w.set_selected_index(idx);
                }
                if let Some(item) = m_sel.get_item(idx as usize) {
                    emit_action(json!({ "target": "search", "type": "selectionChanged", "index": idx, "path": item.path }));
                }
            }
        });

        let m_open = model_rc.clone();
        win.on_open_row(move |idx| {
            if let Some(item) = m_open.get_item(idx.max(0) as usize) {
                emit_action(json!({ "target": "search", "type": "openItem", "path": item.path, "resultType": item.result_type }));
            }
        });

        let m_folder = model_rc.clone();
        win.on_open_row_folder(move |idx| {
            if let Some(item) = m_folder.get_item(idx.max(0) as usize) {
                emit_action(json!({ "target": "search", "type": "openFolder", "path": item.path }));
            }
        });

        let m_admin = model_rc.clone();
        win.on_open_row_admin(move |idx| {
            if let Some(item) = m_admin.get_item(idx.max(0) as usize) {
                emit_action(json!({ "target": "search", "type": "openAsAdmin", "path": item.path }));
            }
        });

        let m_cpath = model_rc.clone();
        win.on_copy_row_path(move |idx| {
            if let Some(item) = m_cpath.get_item(idx.max(0) as usize) {
                emit_action(json!({ "target": "search", "type": "copyPath", "path": item.path }));
            }
        });

        let m_cfile = model_rc.clone();
        win.on_copy_row_file(move |idx| {
            if let Some(item) = m_cfile.get_item(idx.max(0) as usize) {
                emit_action(json!({ "target": "search", "type": "copyFile", "path": item.path }));
            }
        });

        let m_ql = model_rc.clone();
        win.on_quicklook_row(move |idx| {
            if let Some(item) = m_ql.get_item(idx.max(0) as usize) {
                emit_action(json!({ "target": "search", "type": "quickLook", "path": item.path }));
            }
        });

        let m_del = model_rc.clone();
        win.on_delete_row(move |idx| {
            if let Some(item) = m_del.get_item(idx.max(0) as usize) {
                emit_action(json!({ "target": "search", "type": "deleteItem", "path": item.path }));
            }
        });

        let weak_calc = win.as_weak();
        win.on_copy_calc_result(move || {
            if let Some(w) = weak_calc.upgrade() {
                let res = w.get_calc_result().to_string();
                if !res.is_empty() {
                    emit_action(json!({ "target": "search", "type": "copyText", "text": res }));
                }
            }
        });

        let weak_hist = win.as_weak();
        win.on_pick_history(move |q| {
            if let Some(w) = weak_hist.upgrade() {
                w.set_query(q.clone());
                w.invoke_focus_search_input();
            }
            emit_action(json!({ "target": "search", "type": "queryChanged", "query": q.as_str() }));
        });

        win.on_clear_history(move || {
            emit_action(json!({ "target": "search", "type": "clearHistory" }));
        });

        let weak_den = win.as_weak();
        win.on_set_density(move |d| {
            if let Some(w) = weak_den.upgrade() {
                w.set_density(d.clone());
            }
            emit_action(json!({ "target": "search", "type": "setDensity", "density": d.as_str() }));
        });

        let weak_live = win.as_weak();
        win.on_toggle_live_refresh(move || {
            if let Some(w) = weak_live.upgrade() {
                let next = !w.get_live_refresh();
                w.set_live_refresh(next);
                emit_action(json!({ "target": "search", "type": "setLiveRefresh", "enabled": next }));
            }
        });

        win.on_rebuild_index(move || {
            emit_action(json!({ "target": "search", "type": "rebuildIndex" }));
        });

        let weak_pin = win.as_weak();
        win.on_toggle_pin(move || {
            let next = !SEARCH_PINNED.load(Ordering::Acquire);
            SEARCH_PINNED.store(next, Ordering::Release);
            if let Some(w) = weak_pin.upgrade() {
                w.set_is_pinned(next);
                if let Some(hwnd) = extract_win32_hwnd(w.window()) {
                    set_topmost_hwnd(hwnd, next);
                }
            }
            emit_action(json!({ "target": "search", "type": "pinChanged", "pinned": next }));
        });

        let weak_min = win.as_weak();
        win.on_minimize_window(move || {
            if let Some(w) = weak_min.upgrade() {
                if let Some(hwnd) = extract_win32_hwnd(w.window()) {
                    minimize_hwnd(hwnd);
                }
            }
        });

        let weak_max = win.as_weak();
        win.on_toggle_maximize(move || {
            if let Some(w) = weak_max.upgrade() {
                if let Some(hwnd) = extract_win32_hwnd(w.window()) {
                    let next = !is_window_maximized(hwnd);
                    set_maximized_hwnd(hwnd, next);
                    SEARCH_MAXIMIZED.store(next, Ordering::Release);
                    w.set_is_maximized(next);
                }
            }
        });

        let weak_close = win.as_weak();
        win.on_close_window(move || {
            if let Some(w) = weak_close.upgrade() {
                let _ = w.hide();
                if let Some(hwnd) = extract_win32_hwnd(w.window()) {
                    hide_hwnd(hwnd);
                }
                SEARCH_VISIBLE.store(false, Ordering::Release);
            }
            emit_action(json!({ "target": "search", "type": "hidden" }));
        });

        let weak_drag = win.as_weak();
        win.on_begin_drag_move(move || {
            if let Some(w) = weak_drag.upgrade() {
                if let Some(hwnd) = extract_win32_hwnd(w.window()) {
                    begin_window_drag_move(hwnd);
                }
            }
        });

        let weak_resize = win.as_weak();
        win.on_begin_resize(move |edge| {
            if let Some(w) = weak_resize.upgrade() {
                if let Some(hwnd) = extract_win32_hwnd(w.window()) {
                    begin_window_drag_resize(hwnd, edge as u32);
                }
            }
        });

        let m_nav = model_rc.clone();
        let weak_nav = win.as_weak();
        win.on_key_navigate(move |cmd| {
            let count = m_nav.len();
            let cur = m_nav.selected_index();
            match cmd.as_str() {
                "down" => {
                    if count > 0 {
                        let next = (cur + 1).min(count - 1);
                        m_nav.set_selected(next);
                        if let Some(w) = weak_nav.upgrade() {
                            w.set_selected_index(next as i32);
                        }
                    }
                }
                "up" => {
                    if count > 0 {
                        let next = cur.saturating_sub(1);
                        m_nav.set_selected(next);
                        if let Some(w) = weak_nav.upgrade() {
                            w.set_selected_index(next as i32);
                        }
                    }
                }
                "page-down" => {
                    if count > 0 {
                        let next = (cur + 10).min(count - 1);
                        m_nav.set_selected(next);
                        if let Some(w) = weak_nav.upgrade() {
                            w.set_selected_index(next as i32);
                        }
                    }
                }
                "page-up" => {
                    if count > 0 {
                        let next = cur.saturating_sub(10);
                        m_nav.set_selected(next);
                        if let Some(w) = weak_nav.upgrade() {
                            w.set_selected_index(next as i32);
                        }
                    }
                }
                "enter" => {
                    if let Some(w) = weak_nav.upgrade() {
                        if w.get_calc_visible() && count == 0 {
                            let res = w.get_calc_result().to_string();
                            emit_action(json!({ "target": "search", "type": "copyText", "text": res }));
                            return;
                        }
                    }
                    if let Some(item) = m_nav.get_item(cur) {
                        emit_action(json!({ "target": "search", "type": "openItem", "path": item.path, "resultType": item.result_type }));
                    }
                }
                "open-folder" => {
                    if let Some(item) = m_nav.get_item(cur) {
                        emit_action(json!({ "target": "search", "type": "openFolder", "path": item.path }));
                    }
                }
                "copy-path" => {
                    if let Some(item) = m_nav.get_item(cur) {
                        emit_action(json!({ "target": "search", "type": "copyPath", "path": item.path }));
                    }
                }
                _ => {}
            }
        });

        let weak_ime = win.as_weak();
        win.window().on_winit_window_event(move |_winit_win, event| {
            use slint::winit_030::winit::event::{Ime, WindowEvent};
            if let WindowEvent::Ime(ime) = event {
                if let Some(w) = weak_ime.upgrade() {
                    match ime {
                        Ime::Preedit(text, _) => w.set_ime_composing(!text.is_empty()),
                        Ime::Commit(_) | Ime::Disabled => w.set_ime_composing(false),
                        Ime::Enabled => {}
                    }
                }
            }
            slint::winit_030::EventResult::Propagate
        });

        let cloned = win.clone_strong();
        self.search_win = Some(win);
        Some(cloned)
    }

    fn ensure_search_subclassed(&self, win: &SearchPopupWindow) {
        if let Some(hwnd) = extract_win32_hwnd(win.window()) {
            let raw_h = hwnd.0 as isize;
            if SEARCH_HWND.load(Ordering::Acquire) != raw_h {
                SEARCH_HWND.store(raw_h, Ordering::Release);
                let weak = win.as_weak();
                let dark = self.appearance.dark;
                attach_window_subclass(
                    hwnd,
                    WindowRole::Search,
                    14,
                    640,
                    420,
                    dark,
                    Rc::new(move |evt| match evt {
                        Win32LocalEvent::CloseRequested => {
                            if let Some(w) = weak.upgrade() {
                                let _ = w.hide();
                            }
                            hide_hwnd(hwnd);
                            SEARCH_VISIBLE.store(false, Ordering::Release);
                            emit_action(json!({ "target": "search", "type": "hidden" }));
                        }
                        Win32LocalEvent::FocusChanged(focused) => {
                            emit_action(json!({ "target": "search", "type": "focusChanged", "focused": focused }));
                        }
                        Win32LocalEvent::MaximizedChanged(max) => {
                            SEARCH_MAXIMIZED.store(max, Ordering::Release);
                            if let Some(w) = weak.upgrade() {
                                w.set_is_maximized(max);
                            }
                            emit_action(json!({ "target": "search", "type": "maximizedChanged", "maximized": max }));
                        }
                        Win32LocalEvent::ImeChanged(composing) => {
                            if let Some(w) = weak.upgrade() {
                                w.set_ime_composing(composing);
                            }
                        }
                        Win32LocalEvent::BoundsCommitted(x, y, w, h) => {
                            emit_action(json!({
                                "target": "search",
                                "type": "boundsCommitted",
                                "x": x, "y": y, "width": w, "height": h
                            }));
                        }
                        Win32LocalEvent::DpiChanged(_) => {}
                    }),
                );
            }
        }
    }

    fn ensure_tray_window(&mut self) -> Option<TrayPopupWindow> {
        if let Some(w) = &self.tray_win {
            return Some(w.clone_strong());
        }
        try_register_prefetched_font(Duration::from_millis(120));
        let win = TrayPopupWindow::new().ok()?;
        self.apply_theme_to_window(&win);
        self.apply_tray_i18n(&win);

        win.on_toggle_module(move |id, plugin_id| {
            emit_action(json!({ "target": "tray", "type": "toggleModule", "id": id.as_str(), "pluginId": plugin_id.as_str() }));
        });

        let weak_act = win.as_weak();
        win.on_run_action(move |action| {
            if let Some(w) = weak_act.upgrade() {
                let _ = w.hide();
                if let Some(hwnd) = extract_win32_hwnd(w.window()) {
                    hide_hwnd(hwnd);
                }
                TRAY_VISIBLE.store(false, Ordering::Release);
            }
            emit_action(json!({ "target": "tray", "type": "action", "action": action.as_str() }));
        });

        let weak_pin = win.as_weak();
        win.on_pin_paste(move || {
            if let Some(w) = weak_pin.upgrade() {
                let _ = w.hide();
                if let Some(hwnd) = extract_win32_hwnd(w.window()) {
                    hide_hwnd(hwnd);
                }
                TRAY_VISIBLE.store(false, Ordering::Release);
            }
            emit_action(json!({ "target": "tray", "type": "pinPaste" }));
        });

        win.on_pin_toggle_all_visibility(move || {
            emit_action(json!({ "target": "tray", "type": "pinToggleAllVisibility" }));
        });

        win.on_pin_close_all(move || {
            emit_action(json!({ "target": "tray", "type": "pinCloseAll" }));
        });

        win.on_pin_select_group(move |id| {
            emit_action(json!({ "target": "tray", "type": "pinSelectGroup", "groupId": id }));
        });

        let weak_elev = win.as_weak();
        win.on_toggle_elevated(move || {
            if let Some(w) = weak_elev.upgrade() {
                let _ = w.hide();
                if let Some(hwnd) = extract_win32_hwnd(w.window()) {
                    hide_hwnd(hwnd);
                }
                TRAY_VISIBLE.store(false, Ordering::Release);
            }
            emit_action(json!({ "target": "tray", "type": "toggleElevated" }));
        });

        win.on_update_open_about(move || {
            emit_action(json!({ "target": "tray", "type": "action", "action": "openAbout" }));
        });

        win.on_update_trigger(move || {
            emit_action(json!({ "target": "tray", "type": "updateTrigger" }));
        });

        win.on_restart_now(move || {
            emit_action(json!({ "target": "tray", "type": "restartNow" }));
        });

        let weak_close = win.as_weak();
        win.on_close_tray(move || {
            if let Some(w) = weak_close.upgrade() {
                let _ = w.hide();
                if let Some(hwnd) = extract_win32_hwnd(w.window()) {
                    hide_hwnd(hwnd);
                }
                TRAY_VISIBLE.store(false, Ordering::Release);
            }
            emit_action(json!({ "target": "tray", "type": "hidden" }));
        });

        let weak_exp = win.as_weak();
        win.on_expand_changed(move |_expanded| {
            if let Some(w) = weak_exp.upgrade() {
                emit_action(json!({ "target": "tray", "type": "relayoutRequested", "expanded": w.get_pin_panel_expanded() }));
            }
        });

        let cloned = win.clone_strong();
        self.tray_win = Some(win);
        Some(cloned)
    }

    fn ensure_tray_subclassed(&self, win: &TrayPopupWindow) {
        if let Some(hwnd) = extract_win32_hwnd(win.window()) {
            let raw_h = hwnd.0 as isize;
            if TRAY_HWND.load(Ordering::Acquire) != raw_h {
                TRAY_HWND.store(raw_h, Ordering::Release);
                let dark = self.appearance.dark;
                let weak = win.as_weak();
                attach_window_subclass(
                    hwnd,
                    WindowRole::Tray,
                    16,
                    320,
                    220,
                    dark,
                    Rc::new(move |evt| match evt {
                        Win32LocalEvent::CloseRequested => {
                            if let Some(w) = weak.upgrade() {
                                let _ = w.hide();
                            }
                            hide_hwnd(hwnd);
                            TRAY_VISIBLE.store(false, Ordering::Release);
                            emit_action(json!({ "target": "tray", "type": "hidden" }));
                        }
                        Win32LocalEvent::FocusChanged(focused) => {
                            if !focused && TRAY_VISIBLE.load(Ordering::Acquire) {
                                if let Some(w) = weak.upgrade() {
                                    let _ = w.hide();
                                }
                                hide_hwnd(hwnd);
                                TRAY_VISIBLE.store(false, Ordering::Release);
                                emit_action(json!({ "target": "tray", "type": "hidden" }));
                            }
                        }
                        _ => {}
                    }),
                );
            }
        }
    }

    fn estimate_tray_height_dip(&self, win: &TrayPopupWindow) -> i32 {
        let st = &self.tray_last_state;
        // outer padding (20) + header (24) + top/bottom gaps (16) + footer (34) + buffer (8)
        let mut h = 20 + 24 + 16 + 34 + 8;
        if st.update_badge_visible {
            h += 50;
        }
        if st.pending_restart {
            h += 38;
        }
        // 2×2 核心快捷磁贴 (2 * 48 + 6) + section gap (8)
        h += 102 + 8;
        // 3×4 模块开关网格 (10 padding + rows * 48 + (rows-1) * 5) + section gap (8)
        let normal_count = st.modules.iter().filter(|m| !m.wide).count();
        let rows = ((normal_count + 2) / 3).min(4);
        if rows > 0 {
            h += 10 + (rows as i32) * 48 + ((rows as i32 - 1).max(0)) * 5 + 8;
        }
        // 统一液态玻璃贴图功能卡（8 padding + 32 + 2 + 1 + 2 + 32 = 77）
        if st.capture_active {
            h += 77;
            if win.get_pin_panel_expanded() {
                h += 42;
            }
        }
        h.clamp(280, 640)
    }

    fn apply_tray_state_to_win(&mut self, st: TrayStatePayload) {
        self.tray_last_state = st.clone();
        let Some(win) = self.tray_win.as_ref().map(|w| w.clone_strong()) else {
            return;
        };

        let mut normal: Vec<TrayModuleItemView> = Vec::new();
        for m in &st.modules {
            if !m.wide {
                normal.push(TrayModuleItemView {
                    id: SharedString::from(m.id.as_str()),
                    plugin_id: SharedString::from(m.plugin_id.as_str()),
                    label: SharedString::from(m.label.as_str()),
                    sub_label: SharedString::from(m.sub_label.as_str()),
                    active: m.active,
                    wide: false,
                });
            }
        }
        let active_normal_count = normal.iter().filter(|m| m.active).count();
        let total_normal_count = normal.len();

        let tr = win.global::<TrayI18n>();
        let badge = self.locale.tr_fmt(
            "tray.modulesActive",
            "{{active}}/{{total}}",
            &[
                ("active", &active_normal_count.to_string()),
                ("total", &total_normal_count.to_string()),
            ],
        );
        tr.set_modules_active(SharedString::from(badge));

        let slice_row = |start: usize| -> ModelRc<TrayModuleItemView> {
            let end = (start + 3).min(normal.len());
            if start >= normal.len() {
                ModelRc::from(Rc::new(VecModel::from(Vec::new())))
            } else {
                ModelRc::from(Rc::new(VecModel::from(normal[start..end].to_vec())))
            }
        };
        win.set_grid_row_0(slice_row(0));
        win.set_grid_row_1(slice_row(3));
        win.set_grid_row_2(slice_row(6));
        win.set_grid_row_3(slice_row(9));
        win.set_has_wide_module(false);

        win.set_capture_active(st.capture_active);
        win.set_search_active(st.search_active);
        win.set_clipboard_active(st.clipboard_active);
        win.set_remote_boost_active(st.remote_boost_active);
        win.set_elevated(st.elevated);
        win.set_elevating(st.elevating);
        win.set_pending_restart(st.pending_restart);

        win.set_update_badge_visible(st.update_badge_visible);
        let downloading = st.update_status == "downloading";
        win.set_update_downloading(downloading);
        win.set_update_ready(st.update_ready_to_install);
        win.set_update_progress(st.update_progress);
        let update_title = if downloading {
            self.locale.tr_fmt(
                "about.downloadingProgress",
                "Downloading {{progress}}%",
                &[("progress", &st.update_progress.to_string())],
            )
        } else if st.update_ready_to_install {
            self.locale.tr_fmt(
                "about.updateReadyShort",
                "{{version}} Ready",
                &[("version", &st.update_version)],
            )
        } else {
            self.locale.tr_fmt(
                "about.updateAvailableShort",
                "New {{version}}",
                &[("version", &st.update_version)],
            )
        };
        win.set_update_title(SharedString::from(update_title));
        let action_label = if downloading {
            format!("{}%", st.update_progress)
        } else if st.update_ready_to_install {
            self.locale.tr("about.installNowShort", "Install")
        } else {
            self.locale.tr("about.downloadShort", "Download")
        };
        win.set_update_action_label(SharedString::from(action_label));

        win.set_shortcut_screenshot(SharedString::from(st.shortcut_screenshot));
        win.set_shortcut_recording(SharedString::from(st.shortcut_recording));
        win.set_shortcut_pin_paste(SharedString::from(st.shortcut_pin_paste));
        win.set_shortcut_search(SharedString::from(st.shortcut_search));
        win.set_shortcut_clipboard(SharedString::from(st.shortcut_clipboard));
        win.set_shortcut_emergency_flush(SharedString::from(st.shortcut_emergency_flush));

        win.set_pin_total_count(st.pin_total_count);
        win.set_pin_all_hidden(st.pin_all_hidden);
        let pin_summary = if st.pin_total_count > 0 {
            format!("{} Pins", st.pin_total_count)
        } else {
            String::new()
        };
        win.set_pin_summary_badge(SharedString::from(pin_summary));
        let groups: Vec<TrayPinGroupItemView> = st
            .pin_groups
            .iter()
            .map(|g| TrayPinGroupItemView {
                id: g.id,
                label: SharedString::from(g.label.as_str()),
                count: g.count,
                color: parse_hex_color(&g.color_hex, Color::from_rgb_u8(59, 130, 246)),
                active: g.active,
            })
            .collect();
        win.set_pin_groups(ModelRc::from(Rc::new(VecModel::from(groups))));

        self.position_tray_if_anchored(&win);
    }

    fn position_tray_if_anchored(&self, win: &TrayPopupWindow) {
        let Some(anchor) = &self.tray_last_anchor else {
            return;
        };
        let Some(hwnd) = extract_win32_hwnd(win.window()) else {
            return;
        };
        let dpi = if anchor.dpi >= 96 {
            anchor.dpi
        } else {
            window_dpi(hwnd)
        };
        let scale = (dpi as f32) / 96.0;
        let width_dip = 320;
        let height_dip = self.estimate_tray_height_dip(win);
        let w_px = ((width_dip as f32) * scale).round() as i32;
        let h_px = ((height_dip as f32) * scale).round() as i32;
        let margin_px = (8.0 * scale).round() as i32;
        let max_h = (anchor.work_bottom - anchor.work_top - margin_px * 2).max(240);
        let final_h = h_px.min(max_h);
        let (x, y) = compute_tray_placement(
            anchor.anchor_x,
            anchor.anchor_y,
            anchor.work_left,
            anchor.work_top,
            anchor.work_right,
            anchor.work_bottom,
            w_px,
            final_h,
            margin_px,
        );
        win.window().with_winit_window(|ww| {
            let _ = ww.request_inner_size(LogicalSize::new(
                width_dip as f64,
                ((final_h as f32) / scale).round() as f64,
            ));
            ww.set_outer_position(PhysicalPosition::new(x, y));
        });
        set_window_rect_physical(hwnd, x, y, w_px, final_h, true);
    }

    fn handle_cmd(&mut self, cmd: RuntimeCmd) -> bool {
        match cmd {
            RuntimeCmd::SetAppearance(ap) => {
                self.locale = LocaleBundle::new(
                    &ap.language,
                    ap.rtl_override,
                    ap.custom_strings.clone(),
                );
                self.appearance = ap;
                if let Some(w) = self.search_win.as_ref().map(|w| w.clone_strong()) {
                    self.apply_theme_to_window(&w);
                    self.apply_search_i18n(&w);
                    if let Some(hwnd) = extract_win32_hwnd(w.window()) {
                        apply_window_chrome(
                            hwnd,
                            WindowRole::Search,
                            self.appearance.dark,
                            SEARCH_PINNED.load(Ordering::Acquire),
                        );
                        force_full_repaint(hwnd);
                    }
                }
                if let Some(w) = self.tray_win.as_ref().map(|w| w.clone_strong()) {
                    self.apply_theme_to_window(&w);
                    self.apply_tray_i18n(&w);
                    if let Some(hwnd) = extract_win32_hwnd(w.window()) {
                        apply_window_chrome(hwnd, WindowRole::Tray, self.appearance.dark, true);
                        force_full_repaint(hwnd);
                    }
                }
            }
            RuntimeCmd::SearchShow(payload) => {
                if let Some(win) = self.ensure_search_window() {
                    if !payload.folder_scope.is_empty() {
                        win.set_folder_scope_path(SharedString::from(payload.folder_scope.as_str()));
                        win.set_folder_scope_label(SharedString::from(folder_scope_label(&payload.folder_scope)));
                    }
                    SEARCH_PINNED.store(payload.pinned, Ordering::Release);
                    SEARCH_MAXIMIZED.store(payload.maximized, Ordering::Release);
                    win.set_is_pinned(payload.pinned);
                    win.set_is_maximized(payload.maximized);

                    let _ = win.show();
                    self.ensure_search_subclassed(&win);
                    let mut placed_now = false;
                    if let Some(hwnd) = extract_win32_hwnd(win.window()) {
                        placed_now = true;
                        apply_window_chrome(hwnd, WindowRole::Search, self.appearance.dark, payload.pinned);
                        if !payload.maximized && payload.width > 200 && payload.height > 200 {
                            let scale = (window_dpi(hwnd) as f64) / 96.0;
                            win.window().with_winit_window(|ww| {
                                let _ = ww.request_inner_size(LogicalSize::new(
                                    (payload.width as f64) / scale,
                                    (payload.height as f64) / scale,
                                ));
                                ww.set_outer_position(PhysicalPosition::new(payload.x, payload.y));
                            });
                            set_window_rect_physical(
                                hwnd,
                                payload.x,
                                payload.y,
                                payload.width,
                                payload.height,
                                payload.pinned,
                            );
                        }
                        show_and_focus_hwnd(hwnd, payload.maximized);
                        apply_universal_rounded_corners(hwnd);
                        force_full_repaint(hwnd);
                    }
                    SEARCH_VISIBLE.store(true, Ordering::Release);
                    if payload.focus_input {
                        win.invoke_focus_search_input();
                    }
                    // 硬锁 3：首帧下一 tick 兜底精准居中落位 + 全量强刷（兼容冷启 HWND 延迟物化）
                    let weak_redraw = win.as_weak();
                    let dark_flag = self.appearance.dark;
                    let p_clone = payload.clone();
                    Timer::single_shot(Duration::from_millis(20), move || {
                        if let Some(w) = weak_redraw.upgrade() {
                            if !placed_now {
                                if let Some(h) = extract_win32_hwnd(w.window()) {
                                    apply_window_chrome(h, WindowRole::Search, dark_flag, p_clone.pinned);
                                    if !p_clone.maximized && p_clone.width > 200 && p_clone.height > 200 {
                                        let scale = (window_dpi(h) as f64) / 96.0;
                                        w.window().with_winit_window(|ww| {
                                            let _ = ww.request_inner_size(LogicalSize::new(
                                                (p_clone.width as f64) / scale,
                                                (p_clone.height as f64) / scale,
                                            ));
                                            ww.set_outer_position(PhysicalPosition::new(p_clone.x, p_clone.y));
                                        });
                                        set_window_rect_physical(h, p_clone.x, p_clone.y, p_clone.width, p_clone.height, p_clone.pinned);
                                    }
                                    show_and_focus_hwnd(h, p_clone.maximized);
                                }
                            }
                            w.window().request_redraw();
                            w.window().with_winit_window(|ww| ww.request_redraw());
                            if let Some(h) = extract_win32_hwnd(w.window()) {
                                apply_universal_rounded_corners(h);
                                force_full_repaint(h);
                            }
                        }
                    });
                    emit_action(json!({ "target": "search", "type": "shown" }));
                }
            }
            RuntimeCmd::SearchHide => {
                if let Some(win) = &self.search_win {
                    let _ = win.hide();
                    if let Some(hwnd) = extract_win32_hwnd(win.window()) {
                        hide_hwnd(hwnd);
                    }
                }
                SEARCH_VISIBLE.store(false, Ordering::Release);
            }
            RuntimeCmd::SearchMinimize => {
                if let Some(win) = &self.search_win {
                    if let Some(hwnd) = extract_win32_hwnd(win.window()) {
                        minimize_hwnd(hwnd);
                    }
                }
            }
            RuntimeCmd::SearchSetMaximized(max) => {
                SEARCH_MAXIMIZED.store(max, Ordering::Release);
                if let Some(win) = &self.search_win {
                    win.set_is_maximized(max);
                    if let Some(hwnd) = extract_win32_hwnd(win.window()) {
                        set_maximized_hwnd(hwnd, max);
                    }
                }
            }
            RuntimeCmd::SearchSetPinned(pinned) => {
                SEARCH_PINNED.store(pinned, Ordering::Release);
                if let Some(win) = &self.search_win {
                    win.set_is_pinned(pinned);
                    if let Some(hwnd) = extract_win32_hwnd(win.window()) {
                        set_topmost_hwnd(hwnd, pinned);
                    }
                }
            }
            RuntimeCmd::SearchSetResults(res) => {
                let count = res.items.len();
                self.search_model.replace_all(res.items);
                if let Some(win) = &self.search_win {
                    win.set_results_count(count as i32);
                    win.set_selected_index(0);
                    win.set_is_loading(res.loading);
                    win.set_is_service_starting(res.service_starting);
                    win.set_status_text(SharedString::from(res.status_message.as_str()));
                    win.set_progress_percent(res.progress_percent);
                    let stats = if res.total_indexed_files > 0 {
                        format!(
                            "{} / {}  ({} ms)",
                            count, res.total_indexed_files, res.elapsed_ms
                        )
                    } else {
                        format!("{}  ({} ms)", count, res.elapsed_ms)
                    };
                    win.set_footer_stats_text(SharedString::from(stats));
                }
            }
            RuntimeCmd::SearchSetState(st) => {
                if let Some(win) = &self.search_win {
                    if let Some(p) = st.pinned {
                        SEARCH_PINNED.store(p, Ordering::Release);
                        win.set_is_pinned(p);
                    }
                    if let Some(m) = st.maximized {
                        SEARCH_MAXIMIZED.store(m, Ordering::Release);
                        win.set_is_maximized(m);
                    }
                    if let Some(scope) = st.folder_scope {
                        win.set_folder_scope_label(SharedString::from(folder_scope_label(&scope)));
                        win.set_folder_scope_path(SharedString::from(scope));
                    }
                    if let Some(cat) = st.active_category {
                        win.set_active_category(SharedString::from(cat));
                    }
                    if let Some(q) = st.query {
                        win.set_query(SharedString::from(q));
                    }
                    if let Some(sf) = st.sort_field {
                        win.set_sort_field(SharedString::from(sf));
                    }
                    if let Some(sd) = st.sort_desc {
                        win.set_sort_desc(sd);
                    }
                    if let Some(den) = st.density {
                        win.set_density(SharedString::from(den));
                    }
                    if let Some(lr) = st.live_refresh {
                        win.set_live_refresh(lr);
                    }
                    if let Some(hist) = st.history {
                        let views: Vec<SearchHistoryItemView> = hist
                            .into_iter()
                            .map(|h| SearchHistoryItemView {
                                text: SharedString::from(h.search),
                                count: h.count as i32,
                            })
                            .collect();
                        win.set_history_items(ModelRc::from(Rc::new(VecModel::from(views))));
                    }
                }
            }
            RuntimeCmd::SearchFocusInput => {
                if let Some(win) = &self.search_win {
                    win.invoke_focus_search_input();
                }
            }
            RuntimeCmd::SearchShowToast(msg) => {
                if let Some(win) = &self.search_win {
                    win.set_toast_message(SharedString::from(msg));
                    let weak = win.as_weak();
                    self.search_toast_timer.start(
                        TimerMode::SingleShot,
                        Duration::from_millis(1800),
                        move || {
                            if let Some(w) = weak.upgrade() {
                                w.set_toast_message(SharedString::default());
                            }
                        },
                    );
                }
            }
            RuntimeCmd::TrayShow(anchor) => {
                self.tray_last_anchor = Some(anchor.clone());
                if let Some(win) = self.ensure_tray_window() {
                    let st = self.tray_last_state.clone();
                    self.apply_tray_state_to_win(st);
                    let est_h_dip = self.estimate_tray_height_dip(&win);
                    let dpi_est = if anchor.dpi >= 96 { anchor.dpi } else { 96 };
                    let scale_est = (dpi_est as f32) / 96.0;
                    let w_px = (320.0 * scale_est).round() as i32;
                    let h_px = ((est_h_dip as f32) * scale_est).round() as i32;
                    let margin_px = (8.0 * scale_est).round() as i32;
                    let max_h = (anchor.work_bottom - anchor.work_top - margin_px * 2).max(240);
                    let final_h = h_px.min(max_h);
                    let (tx, ty) = compute_tray_placement(
                        anchor.anchor_x,
                        anchor.anchor_y,
                        anchor.work_left,
                        anchor.work_top,
                        anchor.work_right,
                        anchor.work_bottom,
                        w_px,
                        final_h,
                        margin_px,
                    );
                    let _ = win.show();
                    self.ensure_tray_subclassed(&win);
                    if let Some(hwnd) = extract_win32_hwnd(win.window()) {
                        apply_window_chrome(hwnd, WindowRole::Tray, self.appearance.dark, true);
                        self.position_tray_if_anchored(&win);
                        show_and_focus_hwnd(hwnd, false);
                        force_full_repaint(hwnd);
                    }
                    let weak_tray = win.as_weak();
                    let dark_flag = self.appearance.dark;
                    Timer::single_shot(Duration::from_millis(20), move || {
                        if let Some(w) = weak_tray.upgrade() {
                            if let Some(h) = extract_win32_hwnd(w.window()) {
                                apply_window_chrome(h, WindowRole::Tray, dark_flag, true);
                                w.window().with_winit_window(|ww| {
                                    let _ = ww.request_inner_size(LogicalSize::new(
                                        320.0,
                                        ((final_h as f32) / scale_est).round() as f64,
                                    ));
                                    ww.set_outer_position(PhysicalPosition::new(tx, ty));
                                });
                                set_window_rect_physical(h, tx, ty, w_px, final_h, true);
                                show_and_focus_hwnd(h, false);
                                force_full_repaint(h);
                            }
                            w.window().request_redraw();
                        }
                    });
                    TRAY_VISIBLE.store(true, Ordering::Release);
                    emit_action(json!({ "target": "tray", "type": "shown" }));

                    // 启动 30ms 轻量外部点击边沿捕获与前台切换守卫
                    reset_tray_click_latch();
                    let shown_at = Instant::now();
                    let latch_cleared = Rc::new(Cell::new(false));
                    let weak_watch = win.as_weak();
                    self.tray_autohide_timer.start(
                        TimerMode::Repeated,
                        Duration::from_millis(30),
                        move || {
                            if !TRAY_VISIBLE.load(Ordering::Acquire) {
                                return;
                            }
                            let elapsed = shown_at.elapsed();
                            if elapsed < Duration::from_millis(240) {
                                return;
                            }
                            if !latch_cleared.get() {
                                latch_cleared.set(true);
                                reset_tray_click_latch();
                                return;
                            }
                            if let Some(w) = weak_watch.upgrade() {
                                if let Some(h) = extract_win32_hwnd(w.window()) {
                                    let check_fg = elapsed >= Duration::from_millis(360);
                                    if should_dismiss_tray(h, check_fg) {
                                        let _ = w.hide();
                                        hide_hwnd(h);
                                        TRAY_VISIBLE.store(false, Ordering::Release);
                                        emit_action(json!({ "target": "tray", "type": "hidden" }));
                                    }
                                }
                            }
                        },
                    );
                }
            }
            RuntimeCmd::TrayHide => {
                self.tray_autohide_timer.stop();
                if let Some(win) = &self.tray_win {
                    let _ = win.hide();
                    if let Some(hwnd) = extract_win32_hwnd(win.window()) {
                        hide_hwnd(hwnd);
                    }
                }
                TRAY_VISIBLE.store(false, Ordering::Release);
            }
            RuntimeCmd::TraySetState(st) => {
                self.apply_tray_state_to_win(st);
            }
            RuntimeCmd::TranslatePresent(st) => {
                if let Some(win) = self.ensure_translate_window() {
                    self.apply_translate_state(&win, &st);
                    let _ = win.show();
                    self.ensure_translate_subclassed(&win);
                    if let Some(hwnd) = extract_win32_hwnd(win.window()) {
                        apply_window_chrome(hwnd, WindowRole::Tray, self.appearance.dark, true);
                        self.position_translate_window(&win, &st);
                        show_and_focus_hwnd(hwnd, false);
                        force_full_repaint(hwnd);
                    }
                    TRANSLATE_VISIBLE.store(true, Ordering::Release);
                }
            }
            RuntimeCmd::TranslateHide => {
                if let Some(win) = &self.translate_win {
                    let _ = win.hide();
                    if let Some(hwnd) = extract_win32_hwnd(win.window()) {
                        hide_hwnd(hwnd);
                    }
                }
                TRANSLATE_VISIBLE.store(false, Ordering::Release);
            }
            RuntimeCmd::Shutdown => {
                if let Some(w) = self.search_win.take() {
                    let _ = w.hide();
                }
                if let Some(w) = self.tray_win.take() {
                    let _ = w.hide();
                }
                if let Some(w) = self.translate_win.take() {
                    let _ = w.hide();
                }
                SEARCH_VISIBLE.store(false, Ordering::Release);
                TRAY_VISIBLE.store(false, Ordering::Release);
                TRANSLATE_VISIBLE.store(false, Ordering::Release);
                let _ = slint::quit_event_loop();
                return false;
            }
        }
        true
    }

    fn apply_translate_i18n(&self, win: &QuickTranslatePopupWindow) {
        let tr = win.global::<TranslateI18n>();
        let zh = matches!(
            self.locale.lang,
            crate::i18n::NativeLanguage::ZhCN | crate::i18n::NativeLanguage::ZhTW
        );
        tr.set_badge_selection(SharedString::from(if zh { "划词原文" } else { "Selection" }));
        tr.set_badge_clipboard(SharedString::from(if zh { "剪贴板原文" } else { "Clipboard" }));
        tr.set_translating(SharedString::from(if zh { "正在翻译..." } else { "Translating..." }));
        tr.set_btn_copy(SharedString::from(if zh { "复制译文" } else { "Copy" }));
        tr.set_btn_copied(SharedString::from(if zh { "已复制" } else { "Copied" }));
        tr.set_btn_retry(SharedString::from(if zh { "重试" } else { "Retry" }));

        let opts: Vec<TranslateLangOption> = if zh {
            vec![
                ("auto", "自动检测 / 智能互译"),
                ("zh-CN", "简体中文"),
                ("zh-TW", "繁體中文"),
                ("en", "英语 (English)"),
                ("ja", "日语 (日本語)"),
                ("ko", "韩语 (한국어)"),
                ("fr", "法语 (Français)"),
                ("de", "德语 (Deutsch)"),
                ("es", "西班牙语 (Español)"),
                ("ru", "俄语 (Русский)"),
                ("pt-BR", "葡萄牙语 (Português)"),
            ]
        } else {
            vec![
                ("auto", "Auto Detect"),
                ("zh-CN", "Chinese (Simplified)"),
                ("zh-TW", "Chinese (Traditional)"),
                ("en", "English"),
                ("ja", "Japanese"),
                ("ko", "Korean"),
                ("fr", "French"),
                ("de", "German"),
                ("es", "Spanish"),
                ("ru", "Russian"),
                ("pt-BR", "Portuguese"),
            ]
        }
        .into_iter()
        .map(|(code, label)| TranslateLangOption {
            code: SharedString::from(code),
            label: SharedString::from(label),
        })
        .collect();
        win.set_lang_options(ModelRc::from(Rc::new(VecModel::from(opts))));
    }

    fn ensure_translate_window(&mut self) -> Option<QuickTranslatePopupWindow> {
        if let Some(w) = &self.translate_win {
            return Some(w.clone_strong());
        }
        try_register_prefetched_font(Duration::from_millis(120));
        let win = QuickTranslatePopupWindow::new().ok()?;
        self.apply_theme_to_window(&win);
        self.apply_translate_i18n(&win);

        win.on_select_source_lang(move |code| {
            emit_action(json!({ "target": "translate", "type": "selectSourceLang", "code": code.as_str() }));
        });
        win.on_select_target_lang(move |code| {
            emit_action(json!({ "target": "translate", "type": "selectTargetLang", "code": code.as_str() }));
        });
        win.on_swap_languages(move || {
            emit_action(json!({ "target": "translate", "type": "swapLanguages" }));
        });
        let weak_copy = win.as_weak();
        win.on_copy_result(move || {
            if let Some(w) = weak_copy.upgrade() {
                w.set_copied_feedback(true);
            }
            emit_action(json!({ "target": "translate", "type": "copyResult" }));
        });
        win.on_retry(move || {
            emit_action(json!({ "target": "translate", "type": "retry" }));
        });
        win.on_open_settings(move || {
            emit_action(json!({ "target": "translate", "type": "openSettings" }));
        });
        let weak_pin = win.as_weak();
        win.on_toggle_pin(move || {
            let next = !TRANSLATE_PINNED.load(Ordering::Acquire);
            TRANSLATE_PINNED.store(next, Ordering::Release);
            if let Some(w) = weak_pin.upgrade() {
                w.set_is_pinned(next);
            }
            emit_action(json!({ "target": "translate", "type": "pinChanged", "pinned": next }));
        });
        let weak_close = win.as_weak();
        win.on_close_window(move || {
            if let Some(w) = weak_close.upgrade() {
                if let Some(hwnd) = extract_win32_hwnd(w.window()) {
                    hide_hwnd(hwnd);
                }
                TRANSLATE_VISIBLE.store(false, Ordering::Release);
            }
            emit_action(json!({ "target": "translate", "type": "hidden" }));
        });
        let weak_drag = win.as_weak();
        win.on_begin_drag_move(move || {
            if let Some(w) = weak_drag.upgrade() {
                if let Some(hwnd) = extract_win32_hwnd(w.window()) {
                    begin_window_drag_move(hwnd);
                }
            }
        });

        let cloned = win.clone_strong();
        self.translate_win = Some(win);
        Some(cloned)
    }

    fn ensure_translate_subclassed(&self, win: &QuickTranslatePopupWindow) {
        if let Some(hwnd) = extract_win32_hwnd(win.window()) {
            let raw_h = hwnd.0 as isize;
            if TRANSLATE_HWND.load(Ordering::Acquire) != raw_h {
                TRANSLATE_HWND.store(raw_h, Ordering::Release);
                let dark = self.appearance.dark;
                attach_window_subclass(
                    hwnd,
                    WindowRole::Tray,
                    14,
                    380,
                    172,
                    dark,
                    Rc::new(move |evt| match evt {
                        Win32LocalEvent::CloseRequested => {
                            hide_hwnd(hwnd);
                            TRANSLATE_VISIBLE.store(false, Ordering::Release);
                            emit_action(json!({ "target": "translate", "type": "hidden" }));
                        }
                        Win32LocalEvent::FocusChanged(focused) => {
                            if !focused
                                && !TRANSLATE_PINNED.load(Ordering::Acquire)
                                && TRANSLATE_VISIBLE.load(Ordering::Acquire)
                            {
                                hide_hwnd(hwnd);
                                TRANSLATE_VISIBLE.store(false, Ordering::Release);
                                emit_action(json!({ "target": "translate", "type": "hidden" }));
                            }
                        }
                        _ => {}
                    }),
                );
            }
        }
    }

    fn apply_translate_state(&mut self, win: &QuickTranslatePopupWindow, st: &TranslateStatePayload) {
        self.apply_theme_to_window(win);
        self.apply_translate_i18n(win);
        TRANSLATE_PINNED.store(st.pinned, Ordering::Release);
        win.set_state(SharedString::from(st.state.as_str()));
        win.set_from_clipboard(st.from_clipboard);
        win.set_is_pinned(st.pinned);
        win.set_copied_feedback(false);
        win.set_source_lang_label(SharedString::from(st.source_lang_label.as_str()));
        win.set_target_lang_label(SharedString::from(st.target_lang_label.as_str()));
        win.set_source_text(SharedString::from(st.source_text.as_str()));
        win.set_translated_text(SharedString::from(st.translated_text.as_str()));
        win.set_loading_stage_text(SharedString::from(st.loading_stage_text.as_str()));
        win.set_error_text(SharedString::from(st.error_text.as_str()));
        win.set_provider_label(SharedString::from(st.provider_label.as_str()));
        win.set_provider_detail(SharedString::from(st.provider_detail.as_str()));
        let _ = &self.translate_copy_timer;
    }

    fn position_translate_window(&self, win: &QuickTranslatePopupWindow, st: &TranslateStatePayload) {
        let Some(hwnd) = extract_win32_hwnd(win.window()) else {
            return;
        };
        let dpi = if st.dpi >= 96 { st.dpi } else { window_dpi(hwnd) };
        let scale = (dpi as f32) / 96.0;
        let width_dip = 468;
        let src_lines = ((st.source_text.chars().count() / 36) + 1).clamp(1, 4) as i32;
        let body_chars = if st.state == "ready" {
            st.translated_text.chars().count()
        } else if st.state == "error" {
            st.error_text.chars().count()
        } else {
            32
        };
        let body_lines = ((body_chars / 28) + 1).clamp(2, 12) as i32;
        let height_dip = (128 + src_lines * 18 + body_lines * 22).clamp(210, 480);
        let w_px = ((width_dip as f32) * scale).round() as i32;
        let h_px = ((height_dip as f32) * scale).round() as i32;
        win.window().with_winit_window(|ww| {
            let _ = ww.request_inner_size(LogicalSize::new(width_dip as f64, height_dip as f64));
        });
        if st.reposition && st.work_right > st.work_left && st.work_bottom > st.work_top {
            let margin_px = (12.0 * scale).round() as i32;
            let (x, y) = compute_tray_placement(
                st.anchor_x,
                st.anchor_y,
                st.work_left,
                st.work_top,
                st.work_right,
                st.work_bottom,
                w_px,
                h_px,
                margin_px,
            );
            set_window_rect_physical(hwnd, x, y, w_px, h_px, true);
        }
    }
}

pub fn init_runtime(app_dir: PathBuf, cb: NativeActionCallbackFn, user_data: usize) -> bool {
    if RUNTIME_STARTED.load(Ordering::Acquire) {
        return true;
    }
    RUNTIME_SHUTTING_DOWN.store(false, Ordering::Release);
    if let Ok(mut guard) = global_callback().lock() {
        *guard = Some(CallbackHolder { func: cb, user_data });
    }

    // 后台预解码思源黑体 WOFF2，0 阻塞主线程
    let font_dir = app_dir.clone();
    let _ = thread::Builder::new()
        .name("FuyuKit-NativeFont".to_string())
        .spawn(move || {
            let sfnt = font_loader::load_and_decode_noto_sc_sfnt_from_disk(&font_dir);
            let (lock, cv) = font_prefetch_gate();
            if let Ok(mut g) = lock.lock() {
                g.sfnt = sfnt;
                g.done = true;
                cv.notify_all();
            }
        });

    let (tx, rx) = mpsc::channel::<RuntimeCmd>();
    if let Ok(mut guard) = cmd_tx().lock() {
        *guard = Some(tx);
    }

    let (ready_tx, ready_rx) = mpsc::channel::<bool>();
    let handle = thread::Builder::new()
        .name("FuyuKit-NativeUi".to_string())
        .spawn(move || {
            let mut el_builder =
                slint::winit_030::winit::event_loop::EventLoop::<slint::winit_030::SlintEvent>::with_user_event();
            el_builder.with_any_thread(true);
            let selector = slint::BackendSelector::new()
                .backend_name("winit".to_string())
                .renderer_name("software".to_string())
                .with_winit_event_loop_builder(el_builder)
                .with_winit_window_attributes_hook(|attrs| attrs.with_transparent(false));
            if selector.select().is_err() {
                let _ = ready_tx.send(false);
                return;
            }
            let _ = ready_tx.send(true);

            let state = Rc::new(RefCell::new(UiThreadState::new()));
            let state_poll = state.clone();
            let pump_timer = Timer::default();
            pump_timer.start(TimerMode::Repeated, Duration::from_millis(8), move || {
                while let Ok(cmd) = rx.try_recv() {
                    let keep = state_poll.borrow_mut().handle_cmd(cmd);
                    if !keep {
                        return;
                    }
                }
            });

            let _ = slint::run_event_loop_until_quit();
        });

    match handle {
        Ok(jh) => {
            if let Ok(mut g) = thread_handle().lock() {
                *g = Some(jh);
            }
            let ok = ready_rx.recv_timeout(Duration::from_secs(5)).unwrap_or(false);
            if ok {
                RUNTIME_STARTED.store(true, Ordering::Release);
            }
            ok
        }
        Err(_) => false,
    }
}

pub fn shutdown_runtime() {
    if !RUNTIME_STARTED.load(Ordering::Acquire) {
        return;
    }
    RUNTIME_SHUTTING_DOWN.store(true, Ordering::Release);
    if let Ok(guard) = cmd_tx().lock() {
        if let Some(tx) = guard.as_ref() {
            let _ = tx.send(RuntimeCmd::Shutdown);
        }
    }
    let _ = slint::invoke_from_event_loop(|| {});
    if let Ok(mut g) = thread_handle().lock() {
        if let Some(jh) = g.take() {
            let _ = jh.join();
        }
    }
    RUNTIME_STARTED.store(false, Ordering::Release);
    SEARCH_HWND.store(0, Ordering::Release);
    TRAY_HWND.store(0, Ordering::Release);
}

pub fn set_appearance(ap: AppearancePayload) {
    send_cmd(RuntimeCmd::SetAppearance(ap));
}

pub fn search_show(payload: SearchShowPayload) -> bool {
    send_cmd(RuntimeCmd::SearchShow(payload))
}
pub fn search_hide() {
    send_cmd(RuntimeCmd::SearchHide);
}
pub fn search_minimize() {
    send_cmd(RuntimeCmd::SearchMinimize);
}
pub fn search_set_maximized(maximized: bool) {
    send_cmd(RuntimeCmd::SearchSetMaximized(maximized));
}
pub fn search_set_pinned(pinned: bool) {
    send_cmd(RuntimeCmd::SearchSetPinned(pinned));
}
pub fn search_set_results(res: SearchResultsPayload) {
    send_cmd(RuntimeCmd::SearchSetResults(res));
}
pub fn search_set_state(st: SearchStatePayload) {
    send_cmd(RuntimeCmd::SearchSetState(st));
}
pub fn search_focus_input() {
    send_cmd(RuntimeCmd::SearchFocusInput);
}
pub fn search_show_toast(msg: String) {
    send_cmd(RuntimeCmd::SearchShowToast(msg));
}
pub fn search_get_hwnd() -> isize {
    SEARCH_HWND.load(Ordering::Acquire)
}
pub fn search_is_visible() -> bool {
    let h = SEARCH_HWND.load(Ordering::Acquire);
    if h != 0 {
        let hwnd = HWND(h as *mut std::ffi::c_void);
        is_window_visible(hwnd) && !is_window_minimized(hwnd)
    } else {
        SEARCH_VISIBLE.load(Ordering::Acquire)
    }
}
pub fn search_is_minimized() -> bool {
    let h = SEARCH_HWND.load(Ordering::Acquire);
    h != 0 && is_window_minimized(HWND(h as *mut std::ffi::c_void))
}
pub fn search_is_foreground() -> bool {
    let h = SEARCH_HWND.load(Ordering::Acquire);
    if h == 0 {
        return false;
    }
    let hwnd = HWND(h as *mut std::ffi::c_void);
    is_window_visible(hwnd) && !is_window_minimized(hwnd) && is_window_foreground(hwnd)
}
pub fn search_is_maximized() -> bool {
    SEARCH_MAXIMIZED.load(Ordering::Acquire)
}
pub fn search_is_pinned() -> bool {
    SEARCH_PINNED.load(Ordering::Acquire)
}
pub fn search_get_window_rect() -> Option<(i32, i32, i32, i32)> {
    let h = SEARCH_HWND.load(Ordering::Acquire);
    if h != 0 {
        get_window_rect_physical(HWND(h as *mut std::ffi::c_void))
    } else {
        None
    }
}

pub fn tray_show(payload: TrayShowPayload) -> bool {
    send_cmd(RuntimeCmd::TrayShow(payload))
}
pub fn tray_hide() {
    send_cmd(RuntimeCmd::TrayHide);
}
pub fn tray_set_state(st: TrayStatePayload) {
    send_cmd(RuntimeCmd::TraySetState(st));
}
pub fn tray_get_hwnd() -> isize {
    TRAY_HWND.load(Ordering::Acquire)
}
pub fn tray_is_visible() -> bool {
    let h = TRAY_HWND.load(Ordering::Acquire);
    if h != 0 {
        is_window_visible(HWND(h as *mut std::ffi::c_void))
    } else {
        TRAY_VISIBLE.load(Ordering::Acquire)
    }
}

// ── QuickTranslate 外部接口 ──────────────────────────────────────────────────

pub fn translate_present(st: TranslateStatePayload) -> bool {
    send_cmd(RuntimeCmd::TranslatePresent(st))
}
pub fn translate_hide() {
    send_cmd(RuntimeCmd::TranslateHide);
}
pub fn translate_get_hwnd() -> isize {
    TRANSLATE_HWND.load(Ordering::Acquire)
}
pub fn translate_is_visible() -> bool {
    let h = TRANSLATE_HWND.load(Ordering::Acquire);
    if h != 0 {
        is_window_visible(HWND(h as *mut std::ffi::c_void))
    } else {
        TRANSLATE_VISIBLE.load(Ordering::Acquire)
    }
}

// ── FileLocksmith 独立进程阻塞模式（供 FuyuKit.exe --unlock "<path>" 直接运行） ──

pub fn run_file_locksmith_blocking(
    app_dir: PathBuf,
    payload: LocksmithShowPayload,
    appearance: AppearancePayload,
) -> i32 {
    let sfnt = font_loader::load_and_decode_noto_sc_sfnt_from_disk(&app_dir);
    let mut el_builder =
        slint::winit_030::winit::event_loop::EventLoop::<slint::winit_030::SlintEvent>::with_user_event();
    el_builder.with_any_thread(true);
    let _ = slint::BackendSelector::new()
        .backend_name("winit".to_string())
        .renderer_name("software".to_string())
        .with_winit_event_loop_builder(el_builder)
        .with_winit_window_attributes_hook(|attrs| attrs.with_transparent(false))
        .select();

    let _ = font_loader::register_decoded_noto_sc_sfnt(sfnt);
    let locale = LocaleBundle::new(&appearance.language, appearance.rtl_override, appearance.custom_strings.clone());
    let zh = matches!(
        locale.lang,
        crate::i18n::NativeLanguage::ZhCN | crate::i18n::NativeLanguage::ZhTW
    );

    let Ok(win) = FileLocksmithPopupWindow::new() else {
        return 1;
    };

    let tokens = win.global::<ThemeTokens>();
    tokens.invoke_sync_palette(appearance.dark);
    let is_fuyukawa = appearance.accent_id.eq_ignore_ascii_case("fuyukawa");
    let accent = resolve_accent_color(
        &appearance.accent_id,
        &appearance.accent_hex,
        appearance.dark,
    );
    tokens.set_accent(accent);
    tokens.set_is_fuyukawa(is_fuyukawa);
    tokens.set_is_rtl(locale.is_rtl);
    tokens.set_font_family(SharedString::from(
        locale.lang.primary_font_family(font_loader::cached_noto_sc_family()),
    ));

    let tr = win.global::<LocksmithI18n>();
    tr.set_title(SharedString::from(if zh { "文件占用解锁" } else { "File Locksmith" }));
    tr.set_scanning(SharedString::from(if zh { "正在扫描占用进程..." } else { "Scanning locking processes..." }));
    tr.set_no_locks_title(SharedString::from(if zh { "当前没有任何进程占用此目标" } else { "No locking processes found" }));
    tr.set_no_locks_desc(SharedString::from(if zh { "该文件或文件夹已可自由移动、重命名或删除。" } else { "This file or folder is currently free to move, rename, or delete." }));
    tr.set_path_unknown(SharedString::from(if zh { "系统或受限进程路径" } else { "System / restricted process path" }));
    tr.set_btn_end_task(SharedString::from(if zh { "结束进程" } else { "End Task" }));
    tr.set_btn_restart_explorer(SharedString::from(if zh { "重启资源管理器" } else { "Restart Explorer" }));
    tr.set_btn_protected(SharedString::from(if zh { "系统受保护" } else { "Protected" }));
    tr.set_btn_rescan(SharedString::from(if zh { "重新扫描" } else { "Rescan" }));
    tr.set_btn_rescan_admin(SharedString::from(if zh { "管理员重扫" } else { "Rescan as Admin" }));

    let target = payload.target_path.clone();
    win.set_target_path(SharedString::from(target.as_str()));
    win.set_is_elevated(locksmith::is_current_process_elevated());

    let trigger_scan = {
        let weak = win.as_weak();
        let target_scan = target.clone();
        Rc::new(move || {
            if let Some(w) = weak.upgrade() {
                w.set_is_scanning(true);
            }
            let weak_bg = weak.clone();
            let path_bg = target_scan.clone();
            thread::spawn(move || {
                let report = locksmith::scan_target_locks(&path_bg);
                let _ = slint::invoke_from_event_loop(move || {
                    if let Some(w) = weak_bg.upgrade() {
                        let rows: Vec<LockProcessRowView> = report
                            .processes
                            .iter()
                            .map(|p| LockProcessRowView {
                                pid: p.pid as i32,
                                name: SharedString::from(p.display_name.as_str()),
                                exe_path: SharedString::from(p.exe_path.as_str()),
                                risk: SharedString::from(p.risk.as_str()),
                                locked_count: p.locked_count as i32,
                            })
                            .collect();
                        let count = rows.len();
                        w.set_processes(ModelRc::from(Rc::new(VecModel::from(rows))));
                        w.set_process_count(count as i32);
                        w.set_is_elevated(report.elevated);
                        w.set_is_scanning(false);
                        let status = if zh {
                            format!("扫描耗时 {} ms · 发现 {} 个占用进程", report.elapsed_ms, count)
                        } else {
                            format!("Scanned in {} ms · {} locking process(es)", report.elapsed_ms, count)
                        };
                        w.set_status_text(SharedString::from(status));
                        w.set_status_kind(SharedString::from("info"));
                    }
                });
            });
        })
    };

    {
        let scan_cb = trigger_scan.clone();
        win.on_rescan(move || scan_cb());
    }
    {
        let target_admin = target.clone();
        win.on_rescan_as_admin(move || {
            if let Ok(exe) = std::env::current_exe() {
                let exe_s = exe.to_string_lossy().to_string();
                let args = format!("--unlock \"{}\"", target_admin);
                let _ = std::process::Command::new("powershell")
                    .args([
                        "-NoProfile",
                        "-Command",
                        &format!("Start-Process -FilePath '{}' -ArgumentList '{}' -Verb RunAs", exe_s, args),
                    ])
                    .spawn();
                let _ = slint::quit_event_loop();
            }
        });
    }
    {
        let weak = win.as_weak();
        let scan_cb = trigger_scan.clone();
        win.on_end_process(move |pid| {
            match locksmith::terminate_process_safely(pid as u32) {
                Ok(()) => {
                    if let Some(w) = weak.upgrade() {
                        w.set_status_text(SharedString::from(if zh {
                            "进程已终止，正在重新验证..."
                        } else {
                            "Process terminated, rescanning..."
                        }));
                        w.set_status_kind(SharedString::from("ok"));
                    }
                    scan_cb();
                }
                Err(code) => {
                    if let Some(w) = weak.upgrade() {
                        let msg = if code == "access_denied" {
                            if zh { "权限不足，请点击「管理员重扫」" } else { "Access denied. Please rescan as Administrator." }
                        } else {
                            if zh { "无法终止目标进程" } else { "Unable to terminate target process." }
                        };
                        w.set_status_text(SharedString::from(msg));
                        w.set_status_kind(SharedString::from("warn"));
                    }
                }
            }
        });
    }
    {
        let weak = win.as_weak();
        let scan_cb = trigger_scan.clone();
        win.on_restart_explorer(move || {
            if locksmith::restart_explorer_safely() {
                if let Some(w) = weak.upgrade() {
                    w.set_status_text(SharedString::from(if zh {
                        "资源管理器已安全重启"
                    } else {
                        "File Explorer restarted safely."
                    }));
                    w.set_status_kind(SharedString::from("ok"));
                }
                scan_cb();
            }
        });
    }
    win.on_locate_process(move |path| {
        locksmith::locate_file_in_explorer(path.as_str());
    });
    win.on_close_window(move || {
        let _ = slint::quit_event_loop();
    });
    {
        let weak = win.as_weak();
        win.on_begin_drag_move(move || {
            if let Some(w) = weak.upgrade() {
                if let Some(hwnd) = extract_win32_hwnd(w.window()) {
                    begin_window_drag_move(hwnd);
                }
            }
        });
    }

    let _ = win.show();
    if let Some(hwnd) = extract_win32_hwnd(win.window()) {
        attach_window_subclass(
            hwnd,
            WindowRole::Search,
            14,
            560,
            400,
            appearance.dark,
            Rc::new(move |evt| {
                if matches!(evt, Win32LocalEvent::CloseRequested) {
                    let _ = slint::quit_event_loop();
                }
            }),
        );
        if payload.width > 200 && payload.height > 200 {
            set_window_rect_physical(hwnd, payload.x, payload.y, payload.width, payload.height, false);
        }
        show_and_focus_hwnd(hwnd, false);
        force_full_repaint(hwnd);
    }

    trigger_scan();
    let _ = slint::run_event_loop_until_quit();
    0
}
