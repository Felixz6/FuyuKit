/* ─────────────────────────────────────────────────────────────────────────────
 * types.ts — 软件卸载器前端类型与纯函数工具 (可离线 Vitest 单元测试)
 * ───────────────────────────────────────────────────────────────────────────── */

export type AppSourceFilter = 'all' | 'win32' | 'msix';
export type AppSortField = 'name' | 'publisher' | 'size' | 'installDate' | 'version';

export interface InstalledAppItem {
  id: string;
  source: 'win32' | 'msix';
  name: string;
  publisher: string;
  version: string;
  installDate: string;
  installTimestamp?: number;
  estimatedSizeBytes: number;
  sizeComputed: boolean;
  arch: string;
  installLocation: string;
  displayIcon: string;
  uninstallString: string;
  quietUninstallString: string;
  urlInfoAbout: string;
  helpLink: string;
  registryHive: string;
  registryView: string;
  registryKeyPath: string;
  registrySubkey: string;
  packageFullName: string;
  packageFamilyName: string;
  isSystemComponent: boolean;
  isUpdate: boolean;
  isOrphaned: boolean;
  canQuietUninstall: boolean;
  isNonRemovable: boolean;
  requiresAdmin: boolean;
  hasTrace?: boolean;
  traceId?: string;
}

export interface AppUninstallerConfig {
  enabled: boolean;
  hotkey: string;
  useRecycleBin: boolean;
  createRegBackup: boolean;
  showSystemComponents: boolean;
  showUpdates: boolean;
}

export type LeftoverConfidence = 'high' | 'medium' | 'low';

export interface LeftoverItem {
  id: string;
  kind: 'file' | 'dir' | 'shortcut' | 'reg_key' | 'reg_value' | 'service' | 'task';
  category: string;
  path: string;
  valueName: string;
  registryView: string;
  sizeBytes: number;
  confidence: LeftoverConfidence;
  reason: string;
  defaultSelected: boolean;
  requiresAdmin: boolean;
}

export interface LeftoverScanResult {
  appId: string;
  appName: string;
  elapsedMs: number;
  totalBytes: number;
  usedSearchIndex: boolean;
  hasTrace?: boolean;
  traceItemCount?: number;
  items: LeftoverItem[];
}

export interface InstallTraceSummary {
  traceId: string;
  appId: string;
  appName: string;
  publisher: string;
  installLocation: string;
  installerPath: string;
  createdAt: string;
  durationMs: number;
  itemCount: number;
  overflowed: boolean;
  sourceType?: string;
  sourceUrl?: string;
  sourcePageUrl?: string;
  sourceDomain?: string;
  sourceBrowser?: string;
  downloadTaskId?: number;
}

export type InstallMonitorStatus =
  | 'idle'
  | 'snapshotting'
  | 'monitoring'
  | 'diffing'
  | 'saved'
  | 'cancelled'
  | 'error';

export interface InstallMonitorState {
  status: InstallMonitorStatus;
  installerPath: string;
  installerName: string;
  elapsedMs: number;
  rawEventCount: number;
  watchCount: number;
  overflowed: boolean;
  hasSavedTrace: boolean;
  savedTrace: InstallTraceSummary | null;
  error: string;
}

export interface LockedProcessBrief {
  pid: number;
  exeName: string;
  displayName: string;
  risk: 'normal' | 'explorer' | 'critical';
}

export interface CleanupItemOutcome {
  id: string;
  path: string;
  kind: string;
  status: 'deleted' | 'locked' | 'failed' | 'skipped' | 'scheduled_reboot';
  freedBytes: number;
  error: string;
  lockedBy: LockedProcessBrief[];
}

export interface CleanupResult {
  deletedCount: number;
  lockedCount: number;
  failedCount: number;
  skippedCount: number;
  freedBytes: number;
  backupRegPath: string;
  items: CleanupItemOutcome[];
}

export interface UninstallRunResult {
  success: boolean;
  cancelled: boolean;
  timedOut: boolean;
  usedQuiet: boolean;
  isMsix: boolean;
  stillInstalled: boolean;
  exitCode: number;
  error: string;
}

export interface LeftoverGroup {
  category: string;
  items: LeftoverItem[];
  totalBytes: number;
}

export function formatBytes(bytes: number): string {
  if (!Number.isFinite(bytes) || bytes <= 0) return '—';
  const units = ['B', 'KB', 'MB', 'GB', 'TB'];
  let value = bytes;
  let unitIdx = 0;
  while (value >= 1024 && unitIdx < units.length - 1) {
    value /= 1024;
    unitIdx += 1;
  }
  return unitIdx === 0 ? `${Math.round(value)} B` : `${value.toFixed(value >= 100 ? 0 : 1)} ${units[unitIdx]}`;
}

export function buildAppAcronym(name: string): string {
  const parts = name.trim().split(/[^a-zA-Z0-9]+/).filter(Boolean);
  return parts.map((p) => p[0].toLowerCase()).join('');
}

export function filterApps(
  apps: readonly InstalledAppItem[],
  source: AppSourceFilter,
  rawQuery: string,
): InstalledAppItem[] {
  const q = rawQuery.trim().toLowerCase();
  return apps.filter((app) => {
    if (source !== 'all' && app.source !== source) return false;
    if (!q) return true;
    if (app.name.toLowerCase().includes(q)) return true;
    if (app.publisher.toLowerCase().includes(q)) return true;
    if (app.version.toLowerCase().includes(q)) return true;
    if (app.installLocation.toLowerCase().includes(q)) return true;
    if (q.length >= 2 && buildAppAcronym(app.name).startsWith(q)) return true;
    return false;
  });
}

export function compareApps(
  a: InstalledAppItem,
  b: InstalledAppItem,
  field: AppSortField,
  desc: boolean,
): number {
  let cmp: number;
  switch (field) {
    case 'size':
      cmp = (a.estimatedSizeBytes || 0) - (b.estimatedSizeBytes || 0);
      break;
    case 'installDate':
      cmp = (a.installDate || '').localeCompare(b.installDate || '');
      if (cmp === 0) {
        cmp = (a.installTimestamp || 0) - (b.installTimestamp || 0);
      }
      break;
    case 'publisher':
      cmp = (a.publisher || '').localeCompare(b.publisher || '', undefined, { sensitivity: 'base' });
      break;
    case 'version':
      cmp = (a.version || '').localeCompare(b.version || '', undefined, { numeric: true, sensitivity: 'base' });
      break;
    case 'name':
    default:
      cmp = a.name.localeCompare(b.name, undefined, { sensitivity: 'base' });
      break;
  }
  if (cmp === 0) {
    return a.name.localeCompare(b.name, undefined, { sensitivity: 'base' });
  }
  return desc ? -cmp : cmp;
}

const LEFTOVER_CATEGORY_ORDER = [
  'install_dir',
  'appdata_roaming',
  'appdata_local',
  'appdata_locallow',
  'program_data',
  'program_files',
  'shortcuts',
  'temp',
  'user_data',
  'registry',
  'classes',
  'app_paths',
  'startup',
  'mui_cache',
  'firewall',
  'scheduled_task',
  'service',
] as const;

export function groupLeftovers(items: readonly LeftoverItem[]): LeftoverGroup[] {
  const map = new Map<string, LeftoverItem[]>();
  for (const item of items) {
    const key = item.category || 'registry';
    const list = map.get(key);
    if (list) list.push(item);
    else map.set(key, [item]);
  }
  const orderedKeys = [...map.keys()].sort((a, b) => {
    const ia = LEFTOVER_CATEGORY_ORDER.indexOf(a as (typeof LEFTOVER_CATEGORY_ORDER)[number]);
    const ib = LEFTOVER_CATEGORY_ORDER.indexOf(b as (typeof LEFTOVER_CATEGORY_ORDER)[number]);
    if (ia !== -1 && ib !== -1) return ia - ib;
    if (ia !== -1) return -1;
    if (ib !== -1) return 1;
    return a.localeCompare(b);
  });
  return orderedKeys.map((category) => {
    const groupItems = map.get(category) ?? [];
    const totalBytes = groupItems.reduce((sum, x) => sum + (x.sizeBytes || 0), 0);
    return { category, items: groupItems, totalBytes };
  });
}

export function getFullRegistryDisplayPath(app: InstalledAppItem): string {
  if (app.source !== 'win32' || !app.registryHive || !app.registryKeyPath) return '';
  return `${app.registryHive}\\${app.registryKeyPath}`;
}
