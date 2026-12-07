use crate::model::{BrowserIntegrationStatus, SeenBrowserInfo};
use std::path::{Path, PathBuf};
use std::process::Command;

#[cfg(windows)]
use std::os::windows::process::CommandExt;

#[cfg(windows)]
const CREATE_NO_WINDOW: u32 = 0x0800_0000;

/// Locate `misterdownloadmanager-nmhost.exe` next to the host app executable or inside `plugins/`.
pub fn locate_nmhost(host_exe: Option<&Path>) -> Option<PathBuf> {
    let mut candidates = Vec::new();
    if let Some(exe) = host_exe {
        if let Some(dir) = exe.parent() {
            candidates.push(dir.join("misterdownloadmanager-nmhost.exe"));
            candidates.push(dir.join("plugins").join("misterdownloadmanager-nmhost.exe"));
        }
    }
    if let Ok(cur) = std::env::current_exe() {
        if let Some(dir) = cur.parent() {
            candidates.push(dir.join("misterdownloadmanager-nmhost.exe"));
            candidates.push(dir.join("plugins").join("misterdownloadmanager-nmhost.exe"));
        }
    }
    candidates.into_iter().find(|p| p.is_file())
}

/// Locate the unpacked browser extension folder for offline installation.
pub fn locate_extension_folder(host_exe: Option<&Path>) -> PathBuf {
    let mut candidates = Vec::new();
    if let Some(exe) = host_exe {
        if let Some(dir) = exe.parent() {
            candidates.push(dir.join("resources").join("downloader-extension"));
            candidates.push(dir.join("downloader-extension"));
        }
    }
    if let Ok(cur) = std::env::current_exe() {
        if let Some(dir) = cur.parent() {
            candidates.push(dir.join("resources").join("downloader-extension"));
        }
    }
    if let Some(found) = candidates.iter().find(|p| p.is_dir()) {
        return found.clone();
    }
    candidates
        .into_iter()
        .next()
        .unwrap_or_else(|| PathBuf::from("resources").join("downloader-extension"))
}

/// Write `app-path` beside `misterdownloadmanager-nmhost.exe` so the native messaging host
/// launches FuyuKit automatically when a browser triggers a download while closed.
pub fn sync_nmhost_app_path(nmhost: &Path, host_exe: Option<&Path>) {
    let Some(dir) = nmhost.parent() else {
        return;
    };
    let target = host_exe
        .map(PathBuf::from)
        .or_else(|| std::env::current_exe().ok());
    if let Some(exe_path) = target {
        let app_path_file = dir.join("app-path");
        let _ = std::fs::write(app_path_file, exe_path.to_string_lossy().as_bytes());
    }
}

/// Check if Chromium or Firefox native messaging manifest exists beside `nmhost`.
pub fn is_manifest_present(nmhost: &Path) -> bool {
    let Some(dir) = nmhost.parent() else {
        return false;
    };
    dir.join(mdm_ipc::browsers::HOST_MANIFEST).is_file()
        || dir.join("com.misterdownloadmanager.host.firefox.json").is_file()
}

pub fn run_nmhost_command(host_exe: Option<&Path>, flag: &str) -> Result<String, String> {
    let nmhost = locate_nmhost(host_exe)
        .ok_or_else(|| "misterdownloadmanager-nmhost.exe not found beside application".to_owned())?;
    sync_nmhost_app_path(&nmhost, host_exe);

    let mut cmd = Command::new(&nmhost);
    cmd.arg(flag);
    #[cfg(windows)]
    cmd.creation_flags(CREATE_NO_WINDOW);

    let output = cmd
        .output()
        .map_err(|e| format!("failed to launch nmhost ({flag}): {e}"))?;

    if output.status.success() {
        let stdout = String::from_utf8_lossy(&output.stdout).trim().to_owned();
        let stderr = String::from_utf8_lossy(&output.stderr).trim().to_owned();
        if !stdout.is_empty() {
            Ok(stdout)
        } else {
            Ok(stderr)
        }
    } else {
        let stderr = String::from_utf8_lossy(&output.stderr).trim().to_owned();
        let stdout = String::from_utf8_lossy(&output.stdout).trim().to_owned();
        Err(if !stderr.is_empty() {
            stderr
        } else if !stdout.is_empty() {
            stdout
        } else {
            format!("nmhost exited with status {}", output.status)
        })
    }
}

pub fn get_browser_status(host_exe: Option<&Path>, ipc_listening: bool) -> BrowserIntegrationStatus {
    let nmhost = locate_nmhost(host_exe);
    let nmhost_found = nmhost.is_some();
    let registered = nmhost.as_deref().is_some_and(is_manifest_present);
    let nmhost_path = nmhost
        .map(|p| p.to_string_lossy().into_owned())
        .unwrap_or_default();

    let seen_browsers: Vec<SeenBrowserInfo> = mdm_ipc::extension::seen_browsers()
        .into_iter()
        .map(|(name, extension_version)| SeenBrowserInfo {
            name,
            extension_version,
        })
        .collect();

    let ext_folder = locate_extension_folder(host_exe);
    let ext_folder_exists = ext_folder.is_dir();

    BrowserIntegrationStatus {
        nmhost_found,
        nmhost_path,
        registered,
        extension_connected: !seen_browsers.is_empty() || mdm_ipc::extension::seen(),
        seen_browsers,
        chrome_store_url: mdm_ipc::extension::store_page().unwrap_or_else(|| {
            "https://chromewebstore.google.com/detail/mister-download-manager/ejoleppdfgjdndddcjoehopknmlglojp".to_owned()
        }),
        firefox_store_url: mdm_ipc::extension::FIREFOX_PAGE.to_owned(),
        extension_folder: ext_folder.to_string_lossy().into_owned(),
        extension_folder_exists: ext_folder_exists,
        ipc_listening,
    }
}
