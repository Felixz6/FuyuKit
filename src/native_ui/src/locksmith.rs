// ─────────────────────────────────────────────────────────────────────────────
// locksmith.rs — 纯 Rust Windows 文件/目录占用扫描与安全解锁引擎
//
// 双引擎架构:
//   1. Restart Manager API (rstrtmgr.dll 动态加载，5~30ms 极速检出文件占用)；
//   2. 进程安全分级护栏 (Normal / Explorer / CriticalSystem)，严禁强杀系统关键进程；
//   3. 安全终止进程 / 安全重启 explorer.exe / 定位进程可执行文件。
// ─────────────────────────────────────────────────────────────────────────────

use std::collections::HashMap;
use std::ffi::{c_void, OsStr};
use std::os::windows::ffi::OsStrExt;
use std::path::Path;
use std::process::Command;
use std::time::Instant;

use windows::core::{PCWSTR, PWSTR};
use windows::Win32::Foundation::{CloseHandle, ERROR_MORE_DATA, HANDLE, MAX_PATH};
use windows::Win32::Security::{GetTokenInformation, TokenElevation, TOKEN_ELEVATION, TOKEN_QUERY};
use windows::Win32::System::LibraryLoader::{GetProcAddress, LoadLibraryW};
use windows::Win32::System::Threading::{
    GetCurrentProcess, OpenProcess, OpenProcessToken, QueryFullProcessImageNameW,
    TerminateProcess, PROCESS_NAME_WIN32, PROCESS_QUERY_LIMITED_INFORMATION, PROCESS_TERMINATE,
};

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum LockRisk {
    Normal,
    Explorer,
    CriticalSystem,
}

impl LockRisk {
    pub fn as_str(self) -> &'static str {
        match self {
            Self::Normal => "normal",
            Self::Explorer => "explorer",
            Self::CriticalSystem => "critical",
        }
    }
}

#[derive(Debug, Clone)]
pub struct LockedProcessInfo {
    pub pid: u32,
    pub exe_name: String,
    pub exe_path: String,
    pub display_name: String,
    pub risk: LockRisk,
    pub locked_count: u32,
}

#[derive(Debug, Clone)]
pub struct LockScanReport {
    pub target_path: String,
    pub is_directory: bool,
    pub elevated: bool,
    pub elapsed_ms: u64,
    pub processes: Vec<LockedProcessInfo>,
}

fn to_wide_null(s: &str) -> Vec<u16> {
    OsStr::new(s)
        .encode_wide()
        .chain(std::iter::once(0))
        .collect()
}

pub fn is_current_process_elevated() -> bool {
    unsafe {
        let mut token = HANDLE::default();
        if OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &mut token).is_err() {
            return false;
        }
        let mut elev = TOKEN_ELEVATION::default();
        let mut ret_len = 0u32;
        let ok = GetTokenInformation(
            token,
            TokenElevation,
            Some(&mut elev as *mut _ as *mut c_void),
            std::mem::size_of::<TOKEN_ELEVATION>() as u32,
            &mut ret_len,
        )
        .is_ok()
            && elev.TokenIsElevated != 0;
        let _ = CloseHandle(token);
        ok
    }
}

pub fn classify_process_risk(pid: u32, exe_name: &str) -> LockRisk {
    if pid == 0 || pid == 4 {
        return LockRisk::CriticalSystem;
    }
    let lower = exe_name.trim().to_ascii_lowercase();
    if lower == "explorer.exe" {
        return LockRisk::Explorer;
    }
    match lower.as_str() {
        "system"
        | "registry"
        | "smss.exe"
        | "csrss.exe"
        | "wininit.exe"
        | "services.exe"
        | "lsass.exe"
        | "lsaiso.exe"
        | "winlogon.exe"
        | "dwm.exe"
        | "svchost.exe"
        | "memory compression"
        | "fontdrvhost.exe" => LockRisk::CriticalSystem,
        _ => LockRisk::Normal,
    }
}

fn query_process_image_path(pid: u32) -> Option<String> {
    unsafe {
        let h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, false, pid).ok()?;
        let mut buf = vec![0u16; 1024];
        let mut size = buf.len() as u32;
        let ok = QueryFullProcessImageNameW(
            h,
            PROCESS_NAME_WIN32,
            PWSTR(buf.as_mut_ptr()),
            &mut size,
        )
        .is_ok();
        let _ = CloseHandle(h);
        if ok && size > 0 {
            Some(String::from_utf16_lossy(&buf[..size as usize]))
        } else {
            None
        }
    }
}

#[repr(C)]
#[derive(Clone, Copy)]
struct RmUniqueProcess {
    dw_process_id: u32,
    process_start_time_low: u32,
    process_start_time_high: u32,
}

#[repr(C)]
#[derive(Clone, Copy)]
struct RmProcessInfo {
    process: RmUniqueProcess,
    str_app_name: [u16; 256],
    str_service_short_name: [u16; 64],
    application_type: u32,
    app_status: u32,
    ts_session_id: u32,
    b_restartable: i32,
}

fn collect_target_files(target: &Path, out: &mut Vec<String>, cap: usize) {
    if out.len() >= cap {
        return;
    }
    if target.is_file() {
        if let Some(s) = target.to_str() {
            out.push(s.to_string());
        }
        return;
    }
    if target.is_dir() {
        if let Ok(entries) = std::fs::read_dir(target) {
            for entry in entries.flatten() {
                if out.len() >= cap {
                    break;
                }
                let p = entry.path();
                if p.is_file() {
                    if let Some(s) = p.to_str() {
                        out.push(s.to_string());
                    }
                } else if p.is_dir() {
                    collect_target_files(&p, out, cap);
                }
            }
        }
    }
}

fn scan_via_restart_manager(target_path: &str, out: &mut HashMap<u32, LockedProcessInfo>) {
    type RmStartSessionFn = unsafe extern "system" fn(*mut u32, u32, *mut u16) -> u32;
    type RmRegisterResourcesFn = unsafe extern "system" fn(
        u32,
        u32,
        *const PCWSTR,
        u32,
        *const c_void,
        u32,
        *const PCWSTR,
    ) -> u32;
    type RmGetListFn =
        unsafe extern "system" fn(u32, *mut u32, *mut u32, *mut RmProcessInfo, *mut u32) -> u32;
    type RmEndSessionFn = unsafe extern "system" fn(u32) -> u32;

    let mut files = Vec::new();
    let target = Path::new(target_path);
    if target.is_dir() {
        collect_target_files(target, &mut files, 128);
    } else {
        files.push(target_path.to_string());
    }
    if files.is_empty() {
        return;
    }

    unsafe {
        let Ok(hmod) = LoadLibraryW(windows::core::w!("rstrtmgr.dll")) else {
            return;
        };
        let (Some(p_start), Some(p_reg), Some(p_list), Some(p_end)) = (
            GetProcAddress(hmod, windows::core::s!("RmStartSession")),
            GetProcAddress(hmod, windows::core::s!("RmRegisterResources")),
            GetProcAddress(hmod, windows::core::s!("RmGetList")),
            GetProcAddress(hmod, windows::core::s!("RmEndSession")),
        ) else {
            return;
        };

        let rm_start: RmStartSessionFn = std::mem::transmute(p_start);
        let rm_reg: RmRegisterResourcesFn = std::mem::transmute(p_reg);
        let rm_list: RmGetListFn = std::mem::transmute(p_list);
        let rm_end: RmEndSessionFn = std::mem::transmute(p_end);

        let mut session = 0u32;
        let mut session_key = [0u16; 64];
        if rm_start(&mut session, 0, session_key.as_mut_ptr()) != 0 {
            return;
        }

        let wide_storage: Vec<Vec<u16>> = files.iter().map(|f| to_wide_null(f)).collect();
        let ptrs: Vec<PCWSTR> = wide_storage.iter().map(|w| PCWSTR(w.as_ptr())).collect();
        if rm_reg(
            session,
            ptrs.len() as u32,
            ptrs.as_ptr(),
            0,
            std::ptr::null(),
            0,
            std::ptr::null(),
        ) == 0
        {
            let mut needed = 0u32;
            let mut count = 0u32;
            let mut reasons = 0u32;
            let err = rm_list(
                session,
                &mut needed,
                &mut count,
                std::ptr::null_mut(),
                &mut reasons,
            );
            if err == ERROR_MORE_DATA.0 && needed > 0 {
                let mut infos: Vec<RmProcessInfo> =
                    vec![std::mem::zeroed(); (needed as usize).min(256)];
                count = infos.len() as u32;
                if rm_list(
                    session,
                    &mut needed,
                    &mut count,
                    infos.as_mut_ptr(),
                    &mut reasons,
                ) == 0
                {
                    let self_pid = std::process::id();
                    for info in &infos[..count as usize] {
                        let pid = info.process.dw_process_id;
                        if pid == 0 || pid == self_pid {
                            continue;
                        }
                        let app_len = info
                            .str_app_name
                            .iter()
                            .position(|&c| c == 0)
                            .unwrap_or(info.str_app_name.len());
                        let display = String::from_utf16_lossy(&info.str_app_name[..app_len]);
                        let exe_path = query_process_image_path(pid).unwrap_or_default();
                        let exe_name = Path::new(&exe_path)
                            .file_name()
                            .and_then(|s| s.to_str())
                            .map(|s| s.to_string())
                            .unwrap_or_else(|| {
                                if !display.is_empty() {
                                    display.clone()
                                } else {
                                    format!("PID {}", pid)
                                }
                            });
                        let risk = classify_process_risk(pid, &exe_name);
                        let entry = out.entry(pid).or_insert_with(|| LockedProcessInfo {
                            pid,
                            exe_name: exe_name.clone(),
                            exe_path,
                            display_name: if display.is_empty() { exe_name } else { display },
                            risk,
                            locked_count: 0,
                        });
                        entry.locked_count += 1;
                    }
                }
            }
        }
        let _ = rm_end(session);
    }
}

pub fn scan_target_locks(target_path: &str) -> LockScanReport {
    let started = Instant::now();
    let clean = target_path.trim().trim_matches('"').to_string();
    let is_dir = Path::new(&clean).is_dir();
    let mut map: HashMap<u32, LockedProcessInfo> = HashMap::new();
    if !clean.is_empty() {
        scan_via_restart_manager(&clean, &mut map);
    }
    let mut procs: Vec<LockedProcessInfo> = map.into_values().collect();
    procs.sort_by_key(|p| (p.risk as u8, p.exe_name.to_ascii_lowercase(), p.pid));

    LockScanReport {
        target_path: clean,
        is_directory: is_dir,
        elevated: is_current_process_elevated(),
        elapsed_ms: started.elapsed().as_millis() as u64,
        processes: procs,
    }
}

pub fn terminate_process_safely(pid: u32) -> Result<(), &'static str> {
    if pid == 0 || pid == 4 || pid == std::process::id() {
        return Err("protected");
    }
    if let Some(path) = query_process_image_path(pid) {
        if let Some(name) = Path::new(&path).file_name().and_then(|s| s.to_str()) {
            if classify_process_risk(pid, name) == LockRisk::CriticalSystem {
                return Err("protected");
            }
        }
    }
    unsafe {
        let Ok(h) = OpenProcess(PROCESS_TERMINATE, false, pid) else {
            return Err("access_denied");
        };
        let ok = TerminateProcess(h, 1).is_ok();
        let _ = CloseHandle(h);
        if ok {
            Ok(())
        } else {
            Err("terminate_failed")
        }
    }
}

pub fn restart_explorer_safely() -> bool {
    let _ = Command::new("taskkill")
        .args(["/F", "/IM", "explorer.exe"])
        .status();
    std::thread::sleep(std::time::Duration::from_millis(250));
    Command::new("explorer.exe").spawn().is_ok()
}

pub fn locate_file_in_explorer(path: &str) {
    if path.is_empty() || path.len() > MAX_PATH as usize * 4 {
        return;
    }
    let _ = Command::new("explorer.exe")
        .arg(format!("/select,{}", path))
        .spawn();
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn classifies_system_and_explorer_risks() {
        assert_eq!(classify_process_risk(4, "System"), LockRisk::CriticalSystem);
        assert_eq!(classify_process_risk(100, "csrss.exe"), LockRisk::CriticalSystem);
        assert_eq!(classify_process_risk(200, "Explorer.EXE"), LockRisk::Explorer);
        assert_eq!(classify_process_risk(300, "notepad.exe"), LockRisk::Normal);
    }
}
