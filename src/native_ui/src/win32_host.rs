// ─────────────────────────────────────────────────────────────────────────────
// win32_host.rs — 多窗口 Slint Win32 原生融合层（支持 SearchWindow + TrayWindow）
//
// 严格遵守 Tools3000 工程铁律:
//   1. 跨系统通用圆角双保险（Win11 纯硬件 DWMWCP_ROUND / Win10 RGN 降级，最大化 0 圆角）；
//   2. 无边框非客户区保护（WM_NCCALCSIZE 工作区对齐 / WM_NCACTIVATE / 条件 WM_NCPAINT）；
//   3. KeyboardPipeline 拦截 SC_KEYMENU / SC_CONTEXTHELP / WM_HELP / WM_MENUCHAR + IME 追踪；
//   4. 0ms 零阻塞关闭（拦截 WM_CLOSE -> 隐藏不销毁热窗）+ 多屏混合 DPI 精准定位；
//   5. SearchWindow 支持独立任务栏窗口 (WS_EX_APPWINDOW) + 8向缩放 + 拖移 + 失焦回调；
//   6. TrayWindow 支持 WS_EX_TOOLWINDOW | WS_EX_TOPMOST + 失焦自动隐藏回调。
// ─────────────────────────────────────────────────────────────────────────────

use std::cell::RefCell;
use std::collections::HashMap;
use std::ffi::c_void;
use std::rc::Rc;
use std::sync::OnceLock;

use raw_window_handle::{HasWindowHandle, RawWindowHandle};
use windows::Win32::Foundation::{BOOL, HWND, LPARAM, LRESULT, POINT, RECT, WPARAM};
use windows::Win32::Graphics::Dwm::{
    DwmEnableBlurBehindWindow, DwmGetWindowAttribute, DwmIsCompositionEnabled,
    DwmSetWindowAttribute, DWM_BB_ENABLE, DWM_BLURBEHIND, DWMWA_NCRENDERING_ENABLED,
    DWMWA_USE_IMMERSIVE_DARK_MODE, DWMWA_WINDOW_CORNER_PREFERENCE, DWMWCP_DONOTROUND,
    DWMWCP_ROUND,
};
use windows::Win32::Graphics::Gdi::{
    CreateRoundRectRgn, DeleteObject, GetMonitorInfoW, InvalidateRect, MonitorFromWindow,
    RedrawWindow, SetWindowRgn, HRGN, MONITORINFO, MONITOR_DEFAULTTONEAREST, RDW_ALLCHILDREN,
    RDW_FRAME, RDW_INVALIDATE, RDW_UPDATENOW,
};
use windows::Win32::System::LibraryLoader::{GetModuleFileNameW, GetModuleHandleW, GetProcAddress};
use windows::Win32::System::Threading::{AttachThreadInput, GetCurrentThreadId};
use windows::Win32::UI::HiDpi::GetDpiForWindow;
use windows::Win32::UI::Input::KeyboardAndMouse::{
    GetAsyncKeyState, ReleaseCapture, SetActiveWindow, SetFocus, VK_LBUTTON, VK_RBUTTON,
};
use windows::Win32::UI::Shell::{
    DefSubclassProc, ExtractIconExW, RemoveWindowSubclass, SetWindowSubclass,
};
use windows::Win32::UI::WindowsAndMessaging::{
    AllowSetForegroundWindow, BringWindowToTop, GetCursorPos, GetForegroundWindow,
    GetWindowLongPtrW, GetWindowRect, GetWindowThreadProcessId, IsChild, IsIconic, IsWindow,
    IsWindowVisible, IsZoomed, PostMessageW, SendMessageW, SetForegroundWindow, SetWindowLongPtrW,
    SetWindowPos, ShowWindow, ASFW_ANY, GWL_EXSTYLE, HICON, HTCLIENT, HWND_NOTOPMOST, HWND_TOPMOST,
    ICON_BIG, ICON_SMALL, MINMAXINFO, MNC_CLOSE, NCCALCSIZE_PARAMS, SC_CONTEXTHELP, SC_KEYMENU,
    SC_MOVE, SIZE_MINIMIZED, SWP_FRAMECHANGED, SWP_NOACTIVATE, SWP_NOMOVE, SWP_NOSIZE,
    SWP_SHOWWINDOW, SW_HIDE, SW_MAXIMIZE, SW_MINIMIZE, SW_RESTORE, SW_SHOW, SW_SHOWNORMAL,
    WA_INACTIVE, WM_ACTIVATE, WM_CLOSE, WM_DPICHANGED, WM_DWMCOMPOSITIONCHANGED, WM_ENTERSIZEMOVE,
    WM_ERASEBKGND, WM_EXITSIZEMOVE, WM_GETMINMAXINFO, WM_HELP, WM_MENUCHAR, WM_NCACTIVATE,
    WM_NCCALCSIZE, WM_NCDESTROY, WM_NCHITTEST, WM_NCPAINT, WM_SETICON, WM_SIZE, WM_SYSCOMMAND,
    WS_EX_APPWINDOW, WS_EX_TOOLWINDOW, WS_EX_TOPMOST,
};

const NATIVE_UI_SUBCLASS_ID: usize = 0x5433_4E55; // "T3NU"
const WM_IME_STARTCOMPOSITION_MSG: u32 = 0x010D;
const WM_IME_ENDCOMPOSITION_MSG: u32 = 0x010E;

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum WindowRole {
    Search,
    Tray,
}

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum Win32LocalEvent {
    CloseRequested,
    FocusChanged(bool),
    MaximizedChanged(bool),
    ImeChanged(bool),
    DpiChanged(u32),
    BoundsCommitted(i32, i32, i32, i32),
}

pub type WindowEventSink = Rc<dyn Fn(Win32LocalEvent) + 'static>;

struct PerWindowState {
    role: WindowRole,
    corner_radius_dip: i32,
    min_width_dip: i32,
    min_height_dip: i32,
    using_win10_rgn: bool,
    in_size_move: bool,
    last_maximized: bool,
    dark: bool,
    sink: WindowEventSink,
}

thread_local! {
    static WINDOW_STATES: RefCell<HashMap<isize, PerWindowState>> = RefCell::new(HashMap::new());
}

fn is_windows_11_or_greater() -> bool {
    static IS_WIN11: OnceLock<bool> = OnceLock::new();
    *IS_WIN11.get_or_init(|| unsafe {
        #[repr(C)]
        struct RtlOsVersionInfoW {
            dw_os_version_info_size: u32,
            dw_major_version: u32,
            dw_minor_version: u32,
            dw_build_number: u32,
            dw_platform_id: u32,
            sz_csd_version: [u16; 128],
        }
        type RtlGetVersionFn = unsafe extern "system" fn(*mut RtlOsVersionInfoW) -> i32;
        let Ok(ntdll) = GetModuleHandleW(windows::core::w!("ntdll.dll")) else {
            return false;
        };
        let Some(proc_addr) = GetProcAddress(ntdll, windows::core::s!("RtlGetVersion")) else {
            return false;
        };
        let func: RtlGetVersionFn = std::mem::transmute(proc_addr);
        let mut info: RtlOsVersionInfoW = std::mem::zeroed();
        info.dw_os_version_info_size = std::mem::size_of::<RtlOsVersionInfoW>() as u32;
        if func(&mut info) == 0 {
            info.dw_major_version > 10
                || (info.dw_major_version == 10 && info.dw_build_number >= 22000)
        } else {
            false
        }
    })
}

pub fn extract_win32_hwnd(win: &slint::Window) -> Option<HWND> {
    let handle = win.window_handle();
    let raw = handle.window_handle().ok()?.as_raw();
    match raw {
        RawWindowHandle::Win32(h) => Some(HWND(h.hwnd.get() as *mut c_void)),
        _ => None,
    }
}

pub fn window_dpi(hwnd: HWND) -> u32 {
    unsafe {
        let d = GetDpiForWindow(hwnd);
        if d == 0 { 96 } else { d }
    }
}

pub fn is_window_visible(hwnd: HWND) -> bool {
    unsafe { IsWindow(hwnd).as_bool() && IsWindowVisible(hwnd).as_bool() }
}

pub fn is_window_minimized(hwnd: HWND) -> bool {
    unsafe { IsWindow(hwnd).as_bool() && IsIconic(hwnd).as_bool() }
}

pub fn is_window_maximized(hwnd: HWND) -> bool {
    unsafe { IsWindow(hwnd).as_bool() && IsZoomed(hwnd).as_bool() }
}

pub fn is_window_foreground(hwnd: HWND) -> bool {
    unsafe { IsWindow(hwnd).as_bool() && GetForegroundWindow() == hwnd }
}

pub fn attach_window_subclass(
    hwnd: HWND,
    role: WindowRole,
    corner_radius_dip: i32,
    min_width_dip: i32,
    min_height_dip: i32,
    dark: bool,
    sink: WindowEventSink,
) {
    let key = hwnd.0 as isize;
    let already = WINDOW_STATES.with(|m| m.borrow().contains_key(&key));
    WINDOW_STATES.with(|m| {
        m.borrow_mut().insert(
            key,
            PerWindowState {
                role,
                corner_radius_dip,
                min_width_dip,
                min_height_dip,
                using_win10_rgn: false,
                in_size_move: false,
                last_maximized: is_window_maximized(hwnd),
                dark,
                sink,
            },
        );
    });
    if !already {
        unsafe {
            let _ = SetWindowSubclass(hwnd, Some(native_ui_subclass_proc), NATIVE_UI_SUBCLASS_ID, 0);
        }
    }
    apply_window_chrome(hwnd, role, dark, false);
}

/// 缓存当前宿主可执行文件（FuyuKit.exe）的大/小主图标，供独立任务栏原生窗口复用（零句柄泄漏）。
fn host_exe_icons() -> (isize, isize) {
    static ICONS: OnceLock<(isize, isize)> = OnceLock::new();
    *ICONS.get_or_init(|| unsafe {
        let mut path_buf = [0u16; 1024];
        let len = GetModuleFileNameW(None, &mut path_buf) as usize;
        if len == 0 || len >= path_buf.len() {
            return (0, 0);
        }
        path_buf[len] = 0;
        let mut large = HICON::default();
        let mut small = HICON::default();
        let count = ExtractIconExW(
            windows::core::PCWSTR(path_buf.as_ptr()),
            0,
            Some(&mut large),
            Some(&mut small),
            1,
        );
        if count == 0 {
            return (0, 0);
        }
        (large.0 as isize, small.0 as isize)
    })
}

fn bind_host_exe_icons(hwnd: HWND) {
    let (large, small) = host_exe_icons();
    unsafe {
        if large != 0 {
            let _ = SendMessageW(hwnd, WM_SETICON, WPARAM(ICON_BIG as usize), LPARAM(large));
        }
        if small != 0 {
            let _ = SendMessageW(hwnd, WM_SETICON, WPARAM(ICON_SMALL as usize), LPARAM(small));
        }
    }
}

pub fn apply_window_chrome(hwnd: HWND, role: WindowRole, dark: bool, topmost: bool) {
    unsafe {
        if !IsWindow(hwnd).as_bool() {
            return;
        }
        // 强制关闭 DWM BlurBehind 透明合成通道，彻底根治重复点击/显隐后窗口变成透明穿洞
        let bb = DWM_BLURBEHIND {
            dwFlags: DWM_BB_ENABLE,
            fEnable: BOOL::from(false),
            hRgnBlur: HRGN::default(),
            fTransitionOnMaximized: BOOL::from(false),
        };
        let _ = DwmEnableBlurBehindWindow(hwnd, &bb);

        let orig_ex = GetWindowLongPtrW(hwnd, GWL_EXSTYLE);
        let mut ex = orig_ex;
        match role {
            WindowRole::Search => {
                ex |= WS_EX_APPWINDOW.0 as isize;
                ex &= !(WS_EX_TOOLWINDOW.0 as isize);
                if topmost {
                    ex |= WS_EX_TOPMOST.0 as isize;
                } else {
                    ex &= !(WS_EX_TOPMOST.0 as isize);
                }
            }
            WindowRole::Tray => {
                ex |= (WS_EX_TOOLWINDOW.0 | WS_EX_TOPMOST.0) as isize;
                ex &= !(WS_EX_APPWINDOW.0 as isize);
            }
        }
        let ex_changed = ex != orig_ex;
        if ex_changed {
            SetWindowLongPtrW(hwnd, GWL_EXSTYLE, ex);
        }

        let dark_val: BOOL = BOOL::from(dark);
        let _ = DwmSetWindowAttribute(
            hwnd,
            DWMWA_USE_IMMERSIVE_DARK_MODE,
            &dark_val as *const BOOL as *const c_void,
            std::mem::size_of::<BOOL>() as u32,
        );

        let z_order = if matches!(role, WindowRole::Tray) || topmost {
            HWND_TOPMOST
        } else {
            HWND_NOTOPMOST
        };
        let flags = if ex_changed {
            SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_FRAMECHANGED
        } else {
            SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE
        };
        let _ = SetWindowPos(hwnd, z_order, 0, 0, 0, 0, flags);

        if matches!(role, WindowRole::Search) {
            bind_host_exe_icons(hwnd);
        }
    }

    WINDOW_STATES.with(|m| {
        if let Some(st) = m.borrow_mut().get_mut(&(hwnd.0 as isize)) {
            st.dark = dark;
        }
    });
    apply_universal_rounded_corners(hwnd);
}

pub fn apply_universal_rounded_corners(hwnd: HWND) {
    unsafe {
        if !IsWindow(hwnd).as_bool() {
            return;
        }
        let maximized = IsZoomed(hwnd).as_bool();
        let (role, radius_dip) = WINDOW_STATES.with(|m| {
            m.borrow()
                .get(&(hwnd.0 as isize))
                .map(|s| (s.role, s.corner_radius_dip))
                .unwrap_or((WindowRole::Search, 12))
        });

        let dwm_enabled = DwmIsCompositionEnabled()
            .map(|b| b.as_bool())
            .unwrap_or(false);
        let win11 = is_windows_11_or_greater();

        if maximized {
            let pref = DWMWCP_DONOTROUND;
            let _ = DwmSetWindowAttribute(
                hwnd,
                DWMWA_WINDOW_CORNER_PREFERENCE,
                &pref as *const _ as *const c_void,
                std::mem::size_of_val(&pref) as u32,
            );
            let _ = SetWindowRgn(hwnd, HRGN::default(), false);
            WINDOW_STATES.with(|m| {
                if let Some(st) = m.borrow_mut().get_mut(&(hwnd.0 as isize)) {
                    st.using_win10_rgn = false;
                }
            });
            return;
        }

        let mut hw_ok = false;
        if win11 && dwm_enabled {
            let pref = DWMWCP_ROUND;
            hw_ok = DwmSetWindowAttribute(
                hwnd,
                DWMWA_WINDOW_CORNER_PREFERENCE,
                &pref as *const _ as *const c_void,
                std::mem::size_of_val(&pref) as u32,
            )
            .is_ok();
        }

        // Win11 + DWM 上对带 WS_CAPTION 的 SearchWindow 严禁叠加 SetWindowRgn（防止闪现旧式标题栏）
        let need_rgn = match role {
            WindowRole::Search => !hw_ok,
            WindowRole::Tray => !hw_ok,
        };

        if !need_rgn {
            let _ = SetWindowRgn(hwnd, HRGN::default(), false);
            WINDOW_STATES.with(|m| {
                if let Some(st) = m.borrow_mut().get_mut(&(hwnd.0 as isize)) {
                    st.using_win10_rgn = false;
                }
            });
            return;
        }

        let mut rc = RECT::default();
        if GetWindowRect(hwnd, &mut rc).is_ok() {
            let w = (rc.right - rc.left).max(1);
            let h = (rc.bottom - rc.top).max(1);
            let dpi = window_dpi(hwnd) as f32;
            let r_px = ((radius_dip as f32) * (dpi / 96.0)).round() as i32;
            let rgn = CreateRoundRectRgn(0, 0, w + 1, h + 1, r_px * 2, r_px * 2);
            if !rgn.is_invalid() {
                if SetWindowRgn(hwnd, rgn, false) == 0 {
                    let _ = DeleteObject(rgn);
                } else {
                    WINDOW_STATES.with(|m| {
                        if let Some(st) = m.borrow_mut().get_mut(&(hwnd.0 as isize)) {
                            st.using_win10_rgn = true;
                        }
                    });
                }
            }
        }
    }
}

pub fn show_and_focus_hwnd(hwnd: HWND, maximized: bool) {
    unsafe {
        if !IsWindow(hwnd).as_bool() {
            return;
        }
        let was_topmost = (GetWindowLongPtrW(hwnd, GWL_EXSTYLE) & (WS_EX_TOPMOST.0 as isize)) != 0;
        let fg = GetForegroundWindow();
        let fg_tid = if !fg.0.is_null() {
            GetWindowThreadProcessId(fg, None)
        } else {
            0
        };
        let cur_tid = GetCurrentThreadId();
        let attached =
            fg_tid != 0 && fg_tid != cur_tid && AttachThreadInput(fg_tid, cur_tid, true).as_bool();

        let _ = AllowSetForegroundWindow(ASFW_ANY);
        if IsIconic(hwnd).as_bool() {
            let _ = ShowWindow(hwnd, SW_RESTORE);
            if maximized {
                let _ = ShowWindow(hwnd, SW_MAXIMIZE);
            }
        } else if maximized {
            let _ = ShowWindow(hwnd, SW_MAXIMIZE);
        } else {
            let _ = ShowWindow(hwnd, SW_SHOWNORMAL);
            let _ = ShowWindow(hwnd, SW_SHOW);
        }

        // 短暂顶置脉冲突破 Windows 前台锁，确保 Alt+Space 100% 浮到浏览器/IDE 之上
        let _ = SetWindowPos(hwnd, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_SHOWWINDOW);
        if !was_topmost {
            let _ = SetWindowPos(hwnd, HWND_NOTOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_SHOWWINDOW);
        }
        let _ = BringWindowToTop(hwnd);
        let _ = SetForegroundWindow(hwnd);
        let _ = SetActiveWindow(hwnd);
        let _ = SetFocus(hwnd);

        if attached {
            let _ = AttachThreadInput(fg_tid, cur_tid, false);
        }
        apply_universal_rounded_corners(hwnd);
    }
}

pub fn hide_hwnd(hwnd: HWND) {
    unsafe {
        if IsWindow(hwnd).as_bool() {
            let _ = ShowWindow(hwnd, SW_HIDE);
        }
    }
}

pub fn minimize_hwnd(hwnd: HWND) {
    unsafe {
        if IsWindow(hwnd).as_bool() {
            let _ = ShowWindow(hwnd, SW_MINIMIZE);
        }
    }
}

pub fn set_maximized_hwnd(hwnd: HWND, maximized: bool) {
    unsafe {
        if IsWindow(hwnd).as_bool() {
            let _ = ShowWindow(hwnd, if maximized { SW_MAXIMIZE } else { SW_RESTORE });
            apply_universal_rounded_corners(hwnd);
        }
    }
}

pub fn set_topmost_hwnd(hwnd: HWND, topmost: bool) {
    unsafe {
        if IsWindow(hwnd).as_bool() {
            let _ = SetWindowPos(
                hwnd,
                if topmost { HWND_TOPMOST } else { HWND_NOTOPMOST },
                0,
                0,
                0,
                0,
                SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE,
            );
        }
    }
}

pub fn set_window_rect_physical(hwnd: HWND, x: i32, y: i32, w: i32, h: i32, topmost: bool) {
    unsafe {
        if !IsWindow(hwnd).as_bool() || w <= 0 || h <= 0 {
            return;
        }
        let z = if topmost { HWND_TOPMOST } else { HWND_NOTOPMOST };
        let _ = SetWindowPos(hwnd, z, x, y, w, h, SWP_NOACTIVATE);
        apply_universal_rounded_corners(hwnd);
    }
}

pub fn begin_window_drag_move(hwnd: HWND) {
    unsafe {
        if !IsWindow(hwnd).as_bool() || IsZoomed(hwnd).as_bool() {
            return;
        }
        let _ = ReleaseCapture();
        let _ = PostMessageW(hwnd, WM_SYSCOMMAND, WPARAM((SC_MOVE | 0x0002) as usize), LPARAM(0));
    }
}

pub fn begin_window_drag_resize(hwnd: HWND, edge_code: u32) {
    unsafe {
        if !IsWindow(hwnd).as_bool() || IsZoomed(hwnd).as_bool() {
            return;
        }
        // edge_code: 1=L, 2=R, 3=T, 4=TL, 5=TR, 6=B, 7=BL, 8=BR (SC_SIZE + edge)
        if !(1..=8).contains(&edge_code) {
            return;
        }
        let _ = ReleaseCapture();
        let _ = PostMessageW(
            hwnd,
            WM_SYSCOMMAND,
            WPARAM((0xF000u32 + edge_code) as usize),
            LPARAM(0),
        );
    }
}

pub fn force_full_repaint(hwnd: HWND) {
    unsafe {
        if IsWindow(hwnd).as_bool() {
            let _ = InvalidateRect(hwnd, None, false);
            let _ = RedrawWindow(
                hwnd,
                None,
                HRGN::default(),
                RDW_INVALIDATE | RDW_UPDATENOW | RDW_ALLCHILDREN | RDW_FRAME,
            );
        }
    }
}

pub fn get_window_rect_physical(hwnd: HWND) -> Option<(i32, i32, i32, i32)> {
    unsafe {
        let mut rc = RECT::default();
        if IsWindow(hwnd).as_bool() && GetWindowRect(hwnd, &mut rc).is_ok() {
            Some((rc.left, rc.top, rc.right - rc.left, rc.bottom - rc.top))
        } else {
            None
        }
    }
}

/// 清除上次点击的异步按键锁存标志（TrayShow 时调用，避免历史残留误触发）
pub fn reset_tray_click_latch() {
    unsafe {
        let _ = GetAsyncKeyState(VK_LBUTTON.0 as i32);
        let _ = GetAsyncKeyState(VK_RBUTTON.0 as i32);
    }
}

/// 托盘自收起巡检（仅在托盘可见时每 30ms 触发，隐藏即停止）：
/// 使用高位+低位 (0x8001) 捕获任意短促点击（包括 20ms 快速轻点任务栏 ^ 按钮），
/// 彻底解决 Win11 隐藏图标溢出面板收起时不派发 WM_ACTIVATE(WA_INACTIVE) 的问题。
pub fn should_dismiss_tray(hwnd: HWND, check_foreground: bool) -> bool {
    unsafe {
        if !IsWindow(hwnd).as_bool() || !IsWindowVisible(hwnd).as_bool() {
            return false;
        }
        // 1. 外部鼠标点击判定（涵盖短促单击任务栏 ^ 按钮、桌面或任意其他窗口）
        let lbtn = (GetAsyncKeyState(VK_LBUTTON.0 as i32) as u16 & 0x8001) != 0;
        let rbtn = (GetAsyncKeyState(VK_RBUTTON.0 as i32) as u16 & 0x8001) != 0;
        if lbtn || rbtn {
            let mut pt = POINT::default();
            let mut rc = RECT::default();
            if GetCursorPos(&mut pt).is_ok() && GetWindowRect(hwnd, &mut rc).is_ok() {
                let inside =
                    pt.x >= rc.left && pt.x <= rc.right && pt.y >= rc.top && pt.y <= rc.bottom;
                if !inside {
                    return true;
                }
            }
        }
        // 2. 外部前台窗口切换判定（涵盖溢出面板关闭、Alt+Tab、Win 键等）
        if check_foreground {
            let fg = GetForegroundWindow();
            if !fg.0.is_null() && fg != hwnd && !IsChild(hwnd, fg).as_bool() {
                return true;
            }
        }
        false
    }
}

pub fn compute_tray_placement(
    anchor_x: i32,
    anchor_y: i32,
    work_left: i32,
    work_top: i32,
    work_right: i32,
    work_bottom: i32,
    width_px: i32,
    height_px: i32,
    margin_px: i32,
) -> (i32, i32) {
    let mut x = anchor_x - width_px / 2;
    let mut y = anchor_y - height_px - margin_px;

    if y < work_top + margin_px {
        y = anchor_y + margin_px;
    }
    if x + width_px > work_right - margin_px {
        x = work_right - margin_px - width_px;
    }
    if x < work_left + margin_px {
        x = work_left + margin_px;
    }
    if y + height_px > work_bottom - margin_px {
        y = work_bottom - margin_px - height_px;
    }
    if y < work_top + margin_px {
        y = work_top + margin_px;
    }
    (x, y)
}

fn emit_local(hwnd: HWND, evt: Win32LocalEvent) {
    let sink = WINDOW_STATES.with(|m| m.borrow().get(&(hwnd.0 as isize)).map(|s| s.sink.clone()));
    if let Some(cb) = sink {
        cb(evt);
    }
}

unsafe extern "system" fn native_ui_subclass_proc(
    hwnd: HWND,
    msg: u32,
    wparam: WPARAM,
    lparam: LPARAM,
    _uid: usize,
    _ref_data: usize,
) -> LRESULT {
    match msg {
        WM_NCDESTROY => {
            WINDOW_STATES.with(|m| {
                m.borrow_mut().remove(&(hwnd.0 as isize));
            });
            let _ = RemoveWindowSubclass(hwnd, Some(native_ui_subclass_proc), NATIVE_UI_SUBCLASS_ID);
            return DefSubclassProc(hwnd, msg, wparam, lparam);
        }
        WM_CLOSE => {
            emit_local(hwnd, Win32LocalEvent::CloseRequested);
            return LRESULT(0);
        }
        WM_ERASEBKGND => {
            // 阻止 DefWindowProc 用透明/零 Alpha 画刷擦除重定向表面导致透明穿洞
            return LRESULT(1);
        }
        WM_SYSCOMMAND => {
            let cmd = (wparam.0 & 0xFFF0) as u32;
            if cmd == SC_KEYMENU || cmd == SC_CONTEXTHELP {
                return LRESULT(0);
            }
        }
        WM_HELP => {
            return LRESULT(0);
        }
        WM_MENUCHAR => {
            return LRESULT(((MNC_CLOSE as usize) << 16) as isize);
        }
        WM_NCCALCSIZE => {
            if wparam.0 != 0 && lparam.0 != 0 {
                let params = &mut *(lparam.0 as *mut NCCALCSIZE_PARAMS);
                if IsZoomed(hwnd).as_bool() {
                    let mon = MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST);
                    let mut mi = MONITORINFO {
                        cbSize: std::mem::size_of::<MONITORINFO>() as u32,
                        ..Default::default()
                    };
                    if GetMonitorInfoW(mon, &mut mi).as_bool() {
                        params.rgrc[0] = mi.rcWork;
                    }
                }
            }
            return LRESULT(0);
        }
        WM_NCHITTEST => {
            // 始终返回 HTCLIENT，由 Slint 内部精准处理 5px 8 向缩放热区与搜索栏拖拽，
            // 彻底杜绝 Win32/winit 默认无边框命中测试将搜索输入区误判为窗口拉伸边导致无法输入。
            return LRESULT(HTCLIENT as isize);
        }
        WM_NCACTIVATE => {
            if !IsIconic(hwnd).as_bool() {
                return LRESULT(1);
            }
        }
        WM_NCPAINT => {
            let mut nc_enabled = BOOL::from(true);
            let _ = DwmGetWindowAttribute(
                hwnd,
                DWMWA_NCRENDERING_ENABLED,
                &mut nc_enabled as *mut BOOL as *mut c_void,
                std::mem::size_of::<BOOL>() as u32,
            );
            let using_rgn = WINDOW_STATES.with(|m| {
                m.borrow()
                    .get(&(hwnd.0 as isize))
                    .map(|s| s.using_win10_rgn)
                    .unwrap_or(false)
            });
            if !nc_enabled.as_bool() || using_rgn {
                return LRESULT(0);
            }
        }
        WM_DWMCOMPOSITIONCHANGED => {
            apply_universal_rounded_corners(hwnd);
        }
        WM_GETMINMAXINFO => {
            if lparam.0 != 0 {
                let mmi = &mut *(lparam.0 as *mut MINMAXINFO);
                let (min_w, min_h) = WINDOW_STATES.with(|m| {
                    m.borrow()
                        .get(&(hwnd.0 as isize))
                        .map(|s| (s.min_width_dip, s.min_height_dip))
                        .unwrap_or((600, 420))
                });
                let scale = (window_dpi(hwnd) as f32) / 96.0;
                mmi.ptMinTrackSize = POINT {
                    x: ((min_w as f32) * scale).round() as i32,
                    y: ((min_h as f32) * scale).round() as i32,
                };
            }
            return LRESULT(0);
        }
        WM_ACTIVATE => {
            let active = (wparam.0 & 0xFFFF) != (WA_INACTIVE as usize);
            emit_local(hwnd, Win32LocalEvent::FocusChanged(active));
        }
        WM_IME_STARTCOMPOSITION_MSG => {
            emit_local(hwnd, Win32LocalEvent::ImeChanged(true));
        }
        WM_IME_ENDCOMPOSITION_MSG => {
            emit_local(hwnd, Win32LocalEvent::ImeChanged(false));
        }
        WM_ENTERSIZEMOVE => {
            WINDOW_STATES.with(|m| {
                if let Some(st) = m.borrow_mut().get_mut(&(hwnd.0 as isize)) {
                    st.in_size_move = true;
                }
            });
        }
        WM_EXITSIZEMOVE => {
            let mut commit_rect = None;
            WINDOW_STATES.with(|m| {
                if let Some(st) = m.borrow_mut().get_mut(&(hwnd.0 as isize)) {
                    st.in_size_move = false;
                    if !IsZoomed(hwnd).as_bool() && !IsIconic(hwnd).as_bool() {
                        commit_rect = get_window_rect_physical(hwnd);
                    }
                }
            });
            apply_universal_rounded_corners(hwnd);
            if let Some((x, y, w, h)) = commit_rect {
                emit_local(hwnd, Win32LocalEvent::BoundsCommitted(x, y, w, h));
            }
        }
        WM_SIZE => {
            if wparam.0 != SIZE_MINIMIZED as usize {
                apply_universal_rounded_corners(hwnd);
                let zoomed = IsZoomed(hwnd).as_bool();
                let changed = WINDOW_STATES.with(|m| {
                    if let Some(st) = m.borrow_mut().get_mut(&(hwnd.0 as isize)) {
                        if st.last_maximized != zoomed {
                            st.last_maximized = zoomed;
                            return true;
                        }
                    }
                    false
                });
                if changed {
                    emit_local(hwnd, Win32LocalEvent::MaximizedChanged(zoomed));
                }
            }
        }
        WM_DPICHANGED => {
            let new_dpi = (wparam.0 & 0xFFFF) as u32;
            apply_universal_rounded_corners(hwnd);
            emit_local(hwnd, Win32LocalEvent::DpiChanged(new_dpi));
        }
        _ => {}
    }

    DefSubclassProc(hwnd, msg, wparam, lparam)
}
