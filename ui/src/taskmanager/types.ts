/* ─────────────────────────────────────────────────────────────────────────────
 * taskmanager/types.ts — 任务管理器前端数据契约与纯函数工具集
 * ───────────────────────────────────────────────────────────────────────────── */

export type TaskManagerTab =
  | 'processes'
  | 'performance'
  | 'history'
  | 'connections'
  | 'services'
  | 'startup'
  | 'locks';
export type ProcessViewMode = 'grouped' | 'tree' | 'flat';
export type ProcessSortField = 'cpu' | 'memory' | 'disk' | 'gpu' | 'name' | 'pid';
export type ProcessPriority =
  | 'realtime'
  | 'high'
  | 'above_normal'
  | 'normal'
  | 'below_normal'
  | 'idle';

export interface TaskManagerConfig {
  enabled: boolean;
  hotkey: string;
  refreshIntervalMs: number;
  defaultTab: TaskManagerTab;
  confirmTerminate: boolean;
}

export interface TaskProcessEntry {
  pid: number;
  parentPid: number;
  name: string;
  displayName: string;
  exePath: string;
  windowTitle: string;
  category: 'app' | 'background' | 'windows';
  priority: ProcessPriority | 'unknown';
  risk: 'normal' | 'explorer' | 'critical';
  cpuPercent: number;
  gpuPercent?: number;
  workingSetBytes: number;
  privateBytes: number;
  ioReadBytesPerSec: number;
  ioWriteBytesPerSec: number;
  threadCount: number;
  handleCount: number;
  hasWindow: boolean;
  efficiencyMode: boolean;
}

export interface TaskDiskPerfEntry {
  index: number;
  name: string;
  model?: string;
  mediaType?: string;
  driveLetters?: string;
  capacityBytes?: number;
  readBytesPerSec: number;
  writeBytesPerSec: number;
  activeTimePct: number;
  avgResponseMs?: number;
  isSystemDisk?: boolean;
  hasPageFile?: boolean;
}

export interface TaskNetAdapterPerfEntry {
  name: string;
  description: string;
  connectionType?: string;
  ipv4?: string;
  ipv6?: string;
  dnsSuffix?: string;
  linkSpeedMbps: number;
  recvBytesPerSec: number;
  sendBytesPerSec: number;
}

export interface TaskPerformanceSnapshot {
  cpu: {
    name: string;
    usagePct: number;
    perCoreUsagePct: number[];
    sockets?: number;
    physicalCores: number;
    logicalCores: number;
    baseMhz: number;
    currentMhz: number;
    virtualizationEnabled?: boolean;
    l1CacheBytes?: number;
    l2CacheBytes?: number;
    l3CacheBytes?: number;
    processCount: number;
    threadCount: number;
    handleCount: number;
    uptimeSeconds: number;
  };
  memory: {
    totalBytes: number;
    usedBytes: number;
    availableBytes: number;
    usagePct: number;
    committedBytes: number;
    commitLimitBytes: number;
    cachedBytes: number;
    pagedPoolBytes: number;
    nonPagedPoolBytes: number;
    speedMTs?: number;
    slotsUsed?: number;
    slotsTotal?: number;
    formFactor?: string;
    hardwareReservedBytes?: number;
  };
  disk: {
    readBytesPerSec: number;
    writeBytesPerSec: number;
    activeTimePct: number;
    avgResponseMs?: number;
    disks: TaskDiskPerfEntry[];
  };
  network: {
    recvBytesPerSec: number;
    sendBytesPerSec: number;
    adapters: TaskNetAdapterPerfEntry[];
  };
  gpu: {
    name: string;
    usagePct: number;
    usageAvailable: boolean;
    dedicatedUsedBytes: number;
    dedicatedTotalBytes: number;
    sharedUsedBytes: number;
    sharedTotalBytes: number;
    tempC?: number;
    tempAvailable?: boolean;
    powerWatts?: number;
    powerAvailable?: boolean;
    fanPct?: number;
    fanAvailable?: boolean;
    driverVersion?: string;
    driverDate?: string;
    directXVersion?: string;
    pciLocation?: string;
  };
}

export interface TaskSnapshotResult {
  timestampMs: number;
  isElevated: boolean;
  performance: TaskPerformanceSnapshot;
  processes: TaskProcessEntry[];
}

export interface TaskConnectionEntry {
  protocol: 'TCP' | 'TCP6' | 'UDP' | 'UDP6';
  localAddr: string;
  localPort: number;
  remoteAddr: string;
  remotePort: number;
  state: string;
  pid: number;
  processName: string;
}

export interface FileLockProcessEntry {
  pid: number;
  exeName: string;
  exePath: string;
  displayName: string;
  lockedPaths: string[];
  risk: 'normal' | 'explorer' | 'critical';
  viaRestartManager: boolean;
  viaHandleScan: boolean;
}

export interface FileLockScanResponse {
  ok: boolean;
  isDirectory: boolean;
  isElevated: boolean;
  inaccessibleProcessCount: number;
  elapsedMs: number;
  targetPath: string;
  processes: FileLockProcessEntry[];
  error?: string;
}

export interface TaskServiceEntry {
  serviceName: string;
  displayName: string;
  status: 'running' | 'stopped' | 'paused' | 'starting' | 'stopping' | 'unknown';
  startType: 'auto' | 'manual' | 'disabled' | 'unknown';
  pid: number;
  binaryPath: string;
}

export interface TaskStartupItem {
  id: string;
  name: string;
  command: string;
  location: 'hkcu_run' | 'hklm_run' | 'hklm_run32' | 'startup_user' | 'startup_common';
  enabled: boolean;
}

export interface TaskHistoryTopProc {
  pid: number;
  name: string;
  cpuPct: number;
  memBytes: number;
}

export interface TaskHistoryPoint {
  epochMs: number;
  cpuPct: number;
  memPct: number;
  diskReadBps: number;
  diskWriteBps: number;
  netRecvBps: number;
  netSendBps: number;
  gpuPct: number;
  topProcs: TaskHistoryTopProc[];
}

export interface TaskSystemIntegrationStatus {
  replaceSystemTaskManager: boolean;
  isElevated: boolean;
}

export interface ProcessTreeRow {
  process: TaskProcessEntry;
  depth: number;
  hasChildren: boolean;
}

export interface ProcessAppGroup {
  key: string;
  category: 'app' | 'background' | 'windows';
  displayName: string;
  name: string;
  exePath: string;
  primary: TaskProcessEntry;
  members: TaskProcessEntry[];
  totalCpuPercent: number;
  totalWorkingSetBytes: number;
  totalDiskReadBps: number;
  totalDiskWriteBps: number;
  totalGpuPercent: number;
  hasCritical: boolean;
  allEfficiencyMode: boolean;
  uniformPriority: TaskProcessEntry['priority'] | null;
}

export function buildAppGroups(
  processes: TaskProcessEntry[],
  sortField: ProcessSortField,
  sortDesc: boolean,
): ProcessAppGroup[] {
  const buckets = new Map<string, TaskProcessEntry[]>();
  for (const p of processes) {
    const rawPath = p.exePath?.trim();
    const key = rawPath
      ? `path:${rawPath.replace(/\//g, '\\').toLowerCase()}`
      : `name:${p.name.trim().toLowerCase()}`;
    const list = buckets.get(key);
    if (list) list.push(p);
    else buckets.set(key, [p]);
  }

  const groups: ProcessAppGroup[] = [];
  for (const [key, members] of buckets) {
    members.sort((a, b) => compareProcesses(a, b, sortField, sortDesc));

    let category: ProcessAppGroup['category'] = 'background';
    let primary = members[0];
    let totalCpuPercent = 0;
    let totalWorkingSetBytes = 0;
    let totalDiskReadBps = 0;
    let totalDiskWriteBps = 0;
    let totalGpuPercent = 0;
    let hasCritical = false;
    let allEfficiencyMode = true;
    const firstPriority = members[0].priority;
    let samePriority = true;

    const pickScore = (p: TaskProcessEntry): number =>
      (p.category === 'app' ? 4 : p.category === 'windows' ? 2 : 0) +
      (p.windowTitle ? 1 : 0);

    for (const p of members) {
      if (p.category === 'app') category = 'app';
      else if (p.category === 'windows' && category !== 'app') category = 'windows';

      const pScore = pickScore(p);
      const bestScore = pickScore(primary);
      if (
        pScore > bestScore ||
        (pScore === bestScore && (
          p.cpuPercent > primary.cpuPercent ||
          (p.cpuPercent === primary.cpuPercent && p.workingSetBytes > primary.workingSetBytes)
        ))
      ) {
        primary = p;
      }

      totalCpuPercent += p.cpuPercent;
      totalWorkingSetBytes += p.workingSetBytes;
      totalDiskReadBps += p.ioReadBytesPerSec;
      totalDiskWriteBps += p.ioWriteBytesPerSec;
      totalGpuPercent += p.gpuPercent ?? 0;
      if (p.risk === 'critical') hasCritical = true;
      if (!p.efficiencyMode) allEfficiencyMode = false;
      if (p.priority !== firstPriority) samePriority = false;
    }

    groups.push({
      key,
      category,
      displayName: primary.displayName || primary.name,
      name: primary.name,
      exePath: primary.exePath,
      primary,
      members,
      totalCpuPercent,
      totalWorkingSetBytes,
      totalDiskReadBps,
      totalDiskWriteBps,
      totalGpuPercent,
      hasCritical,
      allEfficiencyMode,
      uniformPriority: samePriority ? firstPriority : null,
    });
  }

  groups.sort((a, b) => {
    let cmp = 0;
    switch (sortField) {
      case 'cpu':
        cmp = a.totalCpuPercent - b.totalCpuPercent;
        break;
      case 'memory':
        cmp = a.totalWorkingSetBytes - b.totalWorkingSetBytes;
        break;
      case 'disk':
        cmp = (a.totalDiskReadBps + a.totalDiskWriteBps) - (b.totalDiskReadBps + b.totalDiskWriteBps);
        break;
      case 'gpu':
        cmp = a.totalGpuPercent - b.totalGpuPercent;
        break;
      case 'pid':
        cmp = a.primary.pid - b.primary.pid;
        break;
      case 'name':
        cmp = a.displayName.localeCompare(b.displayName);
        break;
    }
    if (cmp === 0) cmp = a.displayName.localeCompare(b.displayName);
    if (cmp === 0) cmp = a.primary.pid - b.primary.pid;
    return sortDesc ? -cmp : cmp;
  });

  return groups;
}

export function formatBytes(bytes: number): string {
  if (!Number.isFinite(bytes) || bytes <= 0) return '0 B';
  const units = ['B', 'KB', 'MB', 'GB', 'TB'];
  let idx = 0;
  let val = bytes;
  while (val >= 1024 && idx < units.length - 1) {
    val /= 1024;
    idx += 1;
  }
  const decimals = idx === 0 ? 0 : val >= 100 ? 0 : val >= 10 ? 1 : 2;
  return `${val.toFixed(decimals)} ${units[idx]}`;
}

export function formatRate(bytesPerSec: number): string {
  if (!Number.isFinite(bytesPerSec) || bytesPerSec <= 0) return '0 B/s';
  return `${formatBytes(bytesPerSec)}/s`;
}

export function formatUptime(seconds: number): string {
  if (!Number.isFinite(seconds) || seconds < 0) return '00:00:00';
  const total = Math.floor(seconds);
  const days = Math.floor(total / 86400);
  const hours = Math.floor((total % 86400) / 3600);
  const mins = Math.floor((total % 3600) / 60);
  const secs = total % 60;
  const pad = (n: number) => String(n).padStart(2, '0');
  if (days > 0) {
    return `${days}d ${pad(hours)}:${pad(mins)}:${pad(secs)}`;
  }
  return `${pad(hours)}:${pad(mins)}:${pad(secs)}`;
}

export function compareProcesses(
  a: TaskProcessEntry,
  b: TaskProcessEntry,
  field: ProcessSortField,
  desc: boolean,
): number {
  let cmp = 0;
  switch (field) {
    case 'cpu':
      cmp = a.cpuPercent - b.cpuPercent;
      break;
    case 'memory':
      cmp = a.workingSetBytes - b.workingSetBytes;
      break;
    case 'disk':
      cmp = (a.ioReadBytesPerSec + a.ioWriteBytesPerSec) - (b.ioReadBytesPerSec + b.ioWriteBytesPerSec);
      break;
    case 'gpu':
      cmp = (a.gpuPercent ?? 0) - (b.gpuPercent ?? 0);
      break;
    case 'pid':
      cmp = a.pid - b.pid;
      break;
    case 'name':
      cmp = a.displayName.localeCompare(b.displayName);
      break;
  }
  if (cmp === 0) {
    cmp = a.pid - b.pid;
  }
  return desc ? -cmp : cmp;
}

export function buildProcessTreeRows(
  processes: TaskProcessEntry[],
  sortField: ProcessSortField,
  sortDesc: boolean,
  collapsedPids: ReadonlySet<number>,
): ProcessTreeRow[] {
  const byPid = new Map<number, TaskProcessEntry>();
  for (const p of processes) {
    byPid.set(p.pid, p);
  }

  const childrenMap = new Map<number, TaskProcessEntry[]>();
  const roots: TaskProcessEntry[] = [];

  for (const p of processes) {
    if (p.parentPid !== 0 && p.parentPid !== p.pid && byPid.has(p.parentPid)) {
      const list = childrenMap.get(p.parentPid);
      if (list) list.push(p);
      else childrenMap.set(p.parentPid, [p]);
    } else {
      roots.push(p);
    }
  }

  const sortList = (list: TaskProcessEntry[]) => {
    list.sort((a, b) => compareProcesses(a, b, sortField, sortDesc));
  };
  sortList(roots);
  for (const list of childrenMap.values()) {
    sortList(list);
  }

  const rows: ProcessTreeRow[] = [];
  const visited = new Set<number>();

  const markHidden = (node: TaskProcessEntry) => {
    if (visited.has(node.pid)) return;
    visited.add(node.pid);
    const kids = childrenMap.get(node.pid) ?? [];
    for (const child of kids) {
      markHidden(child);
    }
  };

  const walk = (node: TaskProcessEntry, depth: number) => {
    if (visited.has(node.pid)) return;
    visited.add(node.pid);
    const kids = childrenMap.get(node.pid) ?? [];
    rows.push({
      process: node,
      depth,
      hasChildren: kids.length > 0,
    });
    if (kids.length > 0) {
      if (collapsedPids.has(node.pid)) {
        for (const child of kids) {
          markHidden(child);
        }
      } else {
        for (const child of kids) {
          walk(child, Math.min(depth + 1, 8));
        }
      }
    }
  };

  for (const r of roots) {
    walk(r, 0);
  }
  // Append any cycle residuals defensively
  for (const p of processes) {
    if (!visited.has(p.pid)) {
      walk(p, 0);
    }
  }
  return rows;
}
