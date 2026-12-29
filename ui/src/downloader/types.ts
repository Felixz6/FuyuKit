/* ─────────────────────────────────────────────────────────────────────────────
 * downloader/types.ts — 下载管理器前端数据契约与纯函数格式化工具
 * ───────────────────────────────────────────────────────────────────────────── */

export type DownloadTaskStatus =
  | 'queued'
  | 'probing'
  | 'downloading'
  | 'verifying'
  | 'paused'
  | 'completed'
  | 'failed';

export interface DownloadCategory {
  id: string;
  name: string;
  extensions: string;
  saveDir: string;
  builtin?: boolean;
}

export interface CategoryResolution {
  categoryId?: string;
  categoryName?: string;
  saveDir: string;
}

export interface DownloaderSettings {
  advanced_integration: boolean;
  browsers: [string, boolean][];
  auto_types: string;
  excluded_sites: string;
  excluded_addresses: string[];
  video_panel: boolean;
  video_panel_sites: string;
  video_panel_compact: boolean;
  video_panel_full: boolean;
  video_panel_scale: number;
  capture_opened: boolean;
  capture_min_kb: number;
  torrent_handler: boolean | null;
  torrent_save_file: boolean;
  default_save_dir: string;
  max_concurrent: number;
  max_connections: number;
  global_speed_limit_kbps: number;
  silent_browser_capture: boolean;
  clipboard_sniffing: boolean;
  category_routing_enabled: boolean;
  remember_last_dir_by_category: boolean;
  categories: DownloadCategory[];
  extension_dir_memory: Record<string, string>;
}

export interface SegmentSnapshot {
  start: number;
  cursor: number;
  end: number;
}

export interface TaskEventRecord {
  seq: number;
  timeMs: number;
  text: string;
}

export interface ProbeResult {
  url: string;
  finalUrl: string;
  fileName: string;
  size?: number;
  webPage: boolean;
}

export interface ChecksumResult {
  md5: string;
  sha1: string;
  sha256: string;
  bytes: number;
}

export interface DownloadTaskRecord {
  id: number;
  url: string;
  finalUrl?: string;
  fileName: string;
  saveDir: string;
  savePath: string;
  size?: number;
  downloaded: number;
  speedBps: number;
  etaSecs?: number;
  status: DownloadTaskStatus;
  error?: string;
  maxConnections: number;
  activeConnections: number;
  resumable?: boolean;
  speedLimitKbps: number;
  createdAtMs: number;
  completedAtMs?: number;
  referer?: string;
  pageUrl?: string;
  userAgent?: string;
  mime?: string;
  sourceBrowser?: string;
  categoryId?: string;
  categoryName?: string;
  segments?: SegmentSnapshot[];
  events?: TaskEventRecord[];
}

export interface TaskCompletedEvent {
  id: number;
  fileName: string;
  saveDir: string;
  savePath: string;
  url: string;
  finalUrl?: string;
  pageUrl?: string;
  sourceBrowser?: string;
  size?: number;
  completedAtMs?: number;
}

export interface DownloaderStateSnapshot {
  tasks: DownloadTaskRecord[];
  totalSpeedBps: number;
  activeCount: number;
  queuedCount: number;
  completedCount: number;
  settings: DownloaderSettings;
}

export interface BrowserHandoffPayload {
  handoffId: number;
  url: string;
  finalUrl?: string;
  fileName: string;
  saveDir: string;
  size?: number;
  mime?: string;
  referer?: string;
  pageUrl?: string;
  cookies?: string;
  userAgent?: string;
  maxConnections: number;
  categoryId?: string;
  categoryName?: string;
}

export interface SeenBrowserInfo {
  name: string;
  extensionVersion: string;
}

export interface BrowserIntegrationStatus {
  nmhostFound: boolean;
  nmhostPath: string;
  registered: boolean;
  extensionConnected: boolean;
  seenBrowsers: SeenBrowserInfo[];
  chromeStoreUrl: string;
  firefoxStoreUrl: string;
  extensionFolder: string;
  extensionFolderExists: boolean;
  ipcListening: boolean;
}

export function formatBytes(bytes?: number | null): string {
  if (bytes === undefined || bytes === null || Number.isNaN(bytes) || bytes < 0) {
    return '--';
  }
  if (bytes === 0) return '0 B';
  const units = ['B', 'KB', 'MB', 'GB', 'TB'];
  const idx = Math.min(Math.floor(Math.log(bytes) / Math.log(1024)), units.length - 1);
  const value = bytes / Math.pow(1024, idx);
  return `${value >= 100 || idx === 0 ? value.toFixed(0) : value.toFixed(1)} ${units[idx]}`;
}

export function formatSpeed(bps: number): string {
  if (!bps || bps <= 0) return '0 B/s';
  return `${formatBytes(bps)}/s`;
}

export function formatEta(secs?: number | null): string {
  if (secs === undefined || secs === null || secs < 0) return '--';
  if (secs < 60) return `${secs}s`;
  const m = Math.floor(secs / 60);
  const s = secs % 60;
  if (m < 60) return `${m}m ${s}s`;
  const h = Math.floor(m / 60);
  const remM = m % 60;
  return `${h}h ${remM}m`;
}

export function calcProgressPercent(task: DownloadTaskRecord): number {
  if (task.status === 'completed') return 100;
  if (!task.size || task.size <= 0) return 0;
  return Math.max(0, Math.min(100, (task.downloaded / task.size) * 100));
}

export function isTrackableInstallerFile(nameOrPath?: string | null): boolean {
  if (!nameOrPath) return false;
  return /\.(exe|msi)$/i.test(nameOrPath.trim());
}
