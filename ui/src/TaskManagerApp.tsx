/* ─────────────────────────────────────────────────────────────────────────────
 * TaskManagerApp.tsx — Tools3000 独立 Apple 液态玻璃任务管理器
 *
 * 核心能力:
 *   1. 进程管理：按应用分组 / 进程树 / 列表、搜索 (Ctrl+F)、多选批量结束、
 *      结束进程树、设置优先级、效率模式 (EcoQoS)、打开文件位置。
 *   2. 实时性能：CPU 总览与每逻辑核心波形、内存、磁盘、网络、GPU 显存与负载。
 *   3. 连接与端口：TCP/UDP 端口占用、按端口/进程筛选、一键定位进程、断开 TCP 连接。
 *   4. 文件占用解锁：直接复用 FileLocksmithEngine 扫描并安全解锁占用进程。
 *   5. 极客体验：按住 Ctrl 临时暂停刷新、Ctrl+1..4 切换视图、100% 同步 Tools3000 主题与强调色。
 * ───────────────────────────────────────────────────────────────────────────── */

import {
  useCallback,
  useEffect,
  useMemo,
  useRef,
  useState,
  type FC,
  type MouseEvent as ReactMouseEvent,
} from 'react';
import {
  Activity,
  AppWindow,
  ChevronDown,
  ChevronRight,
  Clock,
  Cpu,
  FolderOpen,
  HardDrive,
  Leaf,
  LockOpen,
  MemoryStick,
  Minus,
  Network,
  PanelLeftClose,
  PanelLeftOpen,
  Pause,
  Play,
  Power,
  RefreshCw,
  Search,
  Server,
  Shield,
  Square,
  Terminal,
  Copy,
  Trash2,
  GitBranch,
  Layers,
  List,
  Unlink,
  X,
  File as FileIcon,
  Monitor,
} from 'lucide-react';
import { useTranslation } from 'react-i18next';
import { toast } from 'sonner';
import { AppToaster } from './components/AppToaster';
import { CodeBadge } from './components/UIKit';
import { WindowResizeHandles } from './components/WindowResizeHandles';
import { readStoredTheme, useAppearance, type Theme } from './hooks/useAppearance';
import { bridgeRequest, useBridgeEvent } from './hooks/useBridge';
import { initLensMotion } from './utils/lensMotion';
import { SparklineChart } from './taskmanager/SparklineChart';
import { HistoryPanel, RunTaskModal, ServicesPanel, StartupPanel } from './taskmanager/Phase2Panels';
import { useVirtualRows } from './taskmanager/useVirtualRows';
import {
  buildAppGroups,
  buildProcessTreeRows,
  compareProcesses,
  formatBytes,
  formatRate,
  formatUptime,
  type FileLockScanResponse,
  type ProcessAppGroup,
  type ProcessPriority,
  type ProcessSortField,
  type ProcessViewMode,
  type TaskConnectionEntry,
  type TaskManagerConfig,
  type TaskManagerTab,
  type TaskProcessEntry,
  type TaskSnapshotResult,
} from './taskmanager/types';
import './components/TitleBar.css';
import './components/Sidebar.css';
import './components/UIKit.css';
import './App.css';
import './TaskManagerApp.css';

const HISTORY_LENGTH = 60;
const MAX_PROC_ICON_CACHE = 256;
const PROC_ICON_BATCH_MAX = 24;

function normalizeProcessIconKey(exePath: string): string {
  return exePath.trim().replace(/\//g, '\\').toLowerCase();
}

interface HistorySeries {
  cpu: number[];
  perCore: number[][];
  memory: number[];
  diskRead: number[];
  diskWrite: number[];
  netRecv: number[];
  netSend: number[];
  gpu: number[];
}

const EMPTY_HISTORY: HistorySeries = {
  cpu: [],
  perCore: [],
  memory: [],
  diskRead: [],
  diskWrite: [],
  netRecv: [],
  netSend: [],
  gpu: [],
};

const DEFAULT_CONFIG: TaskManagerConfig = {
  enabled: true,
  hotkey: 'Ctrl+Alt+Esc',
  refreshIntervalMs: 1000,
  defaultTab: 'processes',
  confirmTerminate: true,
};

type PerfCategory = 'cpu' | 'memory' | 'disk' | 'network' | 'gpu';

function appendRing(prev: number[], nextVal: number): number[] {
  const arr = prev.length >= HISTORY_LENGTH ? prev.slice(prev.length - HISTORY_LENGTH + 1) : prev.slice();
  arr.push(nextVal);
  return arr;
}

/** 根据逻辑核心总数计算最匀称的网格列数（如 16 核 -> 4x4，杜绝最后一行单个核心落单） */
function resolveCoreGridColumns(coreCount: number): number {
  if (coreCount <= 2) return Math.max(1, coreCount);
  if (coreCount <= 4) return 2;
  if (coreCount <= 6) return 3;
  if (coreCount <= 16) return 4;
  if (coreCount <= 20) return 5;
  if (coreCount <= 24) return 6;
  return 8;
}

export const TaskManagerApp: FC = () => {
  const { t } = useTranslation();
  const [theme, setTheme] = useState<Theme>(() => (readStoredTheme() === 'light' ? 'light' : 'dark'));
  useAppearance((payload) => {
    if (payload.theme === 'light' || payload.theme === 'dark') {
      setTheme(payload.theme);
    }
  });

  // 与设置页 100% 同源的 Lens 液态光学动效引擎（果冻阻尼弹簧 + 指针追光菲涅耳亮边 + 选中锥形流光）
  useEffect(() => initLensMotion(), []);

  const [activeTab, setActiveTab] = useState<TaskManagerTab>('processes');
  const [config, setConfig] = useState<TaskManagerConfig>(DEFAULT_CONFIG);
  const [isMaximized, setIsMaximized] = useState(false);
  const [sidebarCollapsed, setSidebarCollapsed] = useState<boolean>(() => {
    try {
      return localStorage.getItem('tools3000:taskManagerSidebarCollapsed') === '1';
    } catch {
      return false;
    }
  });

  const toggleSidebar = useCallback(() => {
    setSidebarCollapsed((prev) => {
      const next = !prev;
      try {
        localStorage.setItem('tools3000:taskManagerSidebarCollapsed', next ? '1' : '0');
      } catch {
        // ignore storage errors
      }
      return next;
    });
  }, []);

  // Live telemetry state
  const [snapshot, setSnapshot] = useState<TaskSnapshotResult | null>(null);
  const [history, setHistory] = useState<HistorySeries>(EMPTY_HISTORY);
  const [manualPaused, setManualPaused] = useState(false);
  const [ctrlPaused, setCtrlPaused] = useState(false);

  // Process view state
  const [viewMode, setViewMode] = useState<ProcessViewMode>('grouped');
  const [searchQuery, setSearchQuery] = useState('');
  const [sortField, setSortField] = useState<ProcessSortField>('cpu');
  const [sortDesc, setSortDesc] = useState(true);
  const [selectedPids, setSelectedPids] = useState<Set<number>>(new Set());
  const [collapsedPids, setCollapsedPids] = useState<Set<number>>(new Set());
  const [expandedAppGroups, setExpandedAppGroups] = useState<Set<string>>(new Set());
  const [contextMenu, setContextMenu] = useState<{
    x: number;
    y: number;
    process: TaskProcessEntry;
  } | null>(null);

  // Performance view state
  const [perfCategory, setPerfCategory] = useState<PerfCategory>('cpu');
  const [showPerCoreGrid, setShowPerCoreGrid] = useState(true);

  // Connections view state
  const [connections, setConnections] = useState<TaskConnectionEntry[]>([]);
  const [connSearch, setConnSearch] = useState('');
  const [connProtoFilter, setConnProtoFilter] = useState<'ALL' | 'TCP' | 'UDP'>('ALL');
  const [loadingConns, setLoadingConns] = useState(false);

  // File locks view state
  const [lockPath, setLockPath] = useState('');
  const [lockScan, setLockScan] = useState<FileLockScanResponse | null>(null);
  const [scanningLocks, setScanningLocks] = useState(false);

  // Run new task modal state
  const [runTaskOpen, setRunTaskOpen] = useState(false);

  const searchInputRef = useRef<HTMLInputElement | null>(null);
  const procScrollRef = useRef<HTMLDivElement | null>(null);
  const connScrollRef = useRef<HTMLDivElement | null>(null);
  const pollingRef = useRef(false);
  const iconCacheRef = useRef<Map<string, string>>(new Map());
  const inFlightIconsRef = useRef<Set<string>>(new Set());
  const [procIcons, setProcIcons] = useState<Record<string, string>>({});
  const paused = manualPaused || ctrlPaused;

  // Load initial config & window state
  useEffect(() => {
    void bridgeRequest<TaskManagerConfig>('taskManager.getConfig', undefined, { silent: true })
      .then((res) => {
        if (res && typeof res.refreshIntervalMs === 'number') {
          setConfig(res);
          setActiveTab(res.defaultTab || 'processes');
        }
      })
      .catch(() => {});

    void bridgeRequest<{ isMaximized?: boolean }>('taskManager.getWindowState', undefined, { silent: true })
      .then((res) => {
        if (res && typeof res.isMaximized === 'boolean') {
          setIsMaximized(res.isMaximized);
        }
      })
      .catch(() => {});
  }, []);

  useBridgeEvent('taskManager:maximizedChanged', (raw: unknown) => {
    if (raw && typeof raw === 'object' && 'isMaximized' in raw) {
      setIsMaximized(Boolean((raw as { isMaximized: boolean }).isMaximized));
    }
  });

  useBridgeEvent('taskManager:configChanged', (raw: unknown) => {
    if (raw && typeof raw === 'object') {
      setConfig((prev) => ({ ...prev, ...(raw as Partial<TaskManagerConfig>) }));
    }
  });

  // Snapshot polling loop
  const fetchSnapshot = useCallback(async () => {
    if (pollingRef.current || document.hidden) return;
    pollingRef.current = true;
    try {
      const res = await bridgeRequest<TaskSnapshotResult>('taskManager.getSnapshot', undefined, { silent: true });
      if (!res || !res.performance) return;
      setSnapshot(res);
      setHistory((prev) => {
        const cores = res.performance.cpu.perCoreUsagePct || [];
        const nextPerCore = cores.map((val, idx) => appendRing(prev.perCore[idx] || [], val));
        return {
          cpu: appendRing(prev.cpu, res.performance.cpu.usagePct),
          perCore: nextPerCore,
          memory: appendRing(prev.memory, res.performance.memory.usagePct),
          diskRead: appendRing(prev.diskRead, res.performance.disk.readBytesPerSec),
          diskWrite: appendRing(prev.diskWrite, res.performance.disk.writeBytesPerSec),
          netRecv: appendRing(prev.netRecv, res.performance.network.recvBytesPerSec),
          netSend: appendRing(prev.netSend, res.performance.network.sendBytesPerSec),
          gpu: appendRing(prev.gpu, res.performance.gpu.usagePct),
        };
      });
    } catch {
      // ignore transient poll failures
    } finally {
      pollingRef.current = false;
    }
  }, []);

  useEffect(() => {
    if (paused) return;
    const kick = window.setTimeout(() => {
      void fetchSnapshot();
    }, 0);
    const timer = window.setInterval(() => {
      void fetchSnapshot();
    }, Math.max(500, config.refreshIntervalMs));
    return () => {
      window.clearTimeout(kick);
      window.clearInterval(timer);
    };
  }, [paused, config.refreshIntervalMs, fetchSnapshot]);

  // Connections loader
  const fetchConnections = useCallback(async () => {
    setLoadingConns(true);
    try {
      const res = await bridgeRequest<{ connections?: TaskConnectionEntry[] }>(
        'taskManager.getConnections',
        undefined,
        { silent: true },
      );
      if (res && Array.isArray(res.connections)) {
        setConnections(res.connections);
      }
    } finally {
      setLoadingConns(false);
    }
  }, []);

  useEffect(() => {
    if (activeTab !== 'connections') return;
    const kick = window.setTimeout(() => {
      void fetchConnections();
    }, 0);
    if (paused) {
      return () => window.clearTimeout(kick);
    }
    const timer = window.setInterval(() => {
      void fetchConnections();
    }, Math.max(2000, config.refreshIntervalMs * 2));
    return () => {
      window.clearTimeout(kick);
      window.clearInterval(timer);
    };
  }, [activeTab, paused, config.refreshIntervalMs, fetchConnections]);

  // Keyboard shortcuts: hold Ctrl to pause, Ctrl+F focus search, Ctrl+1..4 switch tabs, Escape close menu
  useEffect(() => {
    const onKeyDown = (e: KeyboardEvent) => {
      if (e.key === 'Control' && !e.repeat) {
        setCtrlPaused(true);
      }
      if (e.ctrlKey && e.key.toLowerCase() === 'f') {
        e.preventDefault();
        searchInputRef.current?.focus();
        searchInputRef.current?.select();
        return;
      }
      if (e.ctrlKey && e.key.toLowerCase() === 'b') {
        e.preventDefault();
        toggleSidebar();
        return;
      }
      if (e.ctrlKey && e.key === '1') { e.preventDefault(); setActiveTab('processes'); return; }
      if (e.ctrlKey && e.key === '2') { e.preventDefault(); setActiveTab('performance'); return; }
      if (e.ctrlKey && e.key === '3') { e.preventDefault(); setActiveTab('history'); return; }
      if (e.ctrlKey && e.key === '4') { e.preventDefault(); setActiveTab('connections'); return; }
      if (e.ctrlKey && e.key === '5') { e.preventDefault(); setActiveTab('services'); return; }
      if (e.ctrlKey && e.key === '6') { e.preventDefault(); setActiveTab('startup'); return; }
      if (e.ctrlKey && e.key === '7') { e.preventDefault(); setActiveTab('locks'); return; }
      if (e.key === 'Escape') {
        setContextMenu(null);
        setRunTaskOpen(false);
      }
    };
    const onKeyUp = (e: KeyboardEvent) => {
      if (e.key === 'Control') {
        setCtrlPaused(false);
      }
    };
    const onBlur = () => {
      setCtrlPaused(false);
      setContextMenu(null);
    };
    window.addEventListener('keydown', onKeyDown);
    window.addEventListener('keyup', onKeyUp);
    window.addEventListener('blur', onBlur);
    return () => {
      window.removeEventListener('keydown', onKeyDown);
      window.removeEventListener('keyup', onKeyUp);
      window.removeEventListener('blur', onBlur);
    };
  }, [toggleSidebar]);

  // Close context menu on click outside
  useEffect(() => {
    if (!contextMenu) return;
    const close = () => setContextMenu(null);
    window.addEventListener('click', close);
    return () => window.removeEventListener('click', close);
  }, [contextMenu]);

  // Process actions
  const handleTerminate = useCallback(async (pids: number[], killTree: boolean) => {
    if (pids.length === 0) return;
    if (config.confirmTerminate) {
      const msg = killTree
        ? t('taskManager.confirmKillTree', { count: pids.length })
        : t('taskManager.confirmTerminate', { count: pids.length });
      if (!window.confirm(msg)) return;
    }
    const res = await bridgeRequest<{
      success?: boolean;
      succeededPids?: number[];
      failed?: Array<{ pid: number; error: string }>;
    }>('taskManager.terminateProcesses', { pids, killTree }, { silent: true });

    const okCount = res?.succeededPids?.length ?? 0;
    const failCount = res?.failed?.length ?? 0;
    if (okCount > 0) {
      toast.success(t('taskManager.toastTerminated', { count: okCount }));
      setSelectedPids(new Set());
      void fetchSnapshot();
    }
    if (failCount > 0) {
      toast.error(res?.failed?.[0]?.error || t('taskManager.toastActionFailed'));
    }
  }, [config.confirmTerminate, fetchSnapshot, t]);

  const handleSetPriority = useCallback(async (pid: number, priority: ProcessPriority) => {
    const res = await bridgeRequest<{ success?: boolean; error?: string }>(
      'taskManager.setPriority',
      { pid, priority },
      { silent: true },
    );
    if (res?.success) {
      toast.success(t('taskManager.toastPriorityUpdated'));
      void fetchSnapshot();
    } else {
      toast.error(res?.error || t('taskManager.toastActionFailed'));
    }
  }, [fetchSnapshot, t]);

  const handleToggleEcoMode = useCallback(async (pid: number, nextEnabled: boolean) => {
    const res = await bridgeRequest<{ success?: boolean; error?: string }>(
      'taskManager.setEfficiencyMode',
      { pid, enabled: nextEnabled },
      { silent: true },
    );
    if (res?.success) {
      toast.success(
        nextEnabled ? t('taskManager.toastEcoEnabled') : t('taskManager.toastEcoDisabled'),
      );
      void fetchSnapshot();
    } else {
      toast.error(res?.error || t('taskManager.toastActionFailed'));
    }
  }, [fetchSnapshot, t]);

  const handleOpenLocation = useCallback(async (pid: number) => {
    const res = await bridgeRequest<{ success?: boolean; error?: string }>(
      'taskManager.openProcessLocation',
      { pid },
      { silent: true },
    );
    if (!res?.success) {
      toast.error(res?.error || t('taskManager.toastActionFailed'));
    }
  }, [t]);

  const handleCopyPath = useCallback((path: string) => {
    if (!path) return;
    void navigator.clipboard.writeText(path).then(() => {
      toast.success(t('taskManager.toastPathCopied'));
    });
  }, [t]);

  const handleCloseTcp = useCallback(async (conn: TaskConnectionEntry) => {
    const res = await bridgeRequest<{ success?: boolean; error?: string }>(
      'taskManager.closeTcpConnection',
      {
        localAddr: conn.localAddr,
        localPort: conn.localPort,
        remoteAddr: conn.remoteAddr,
        remotePort: conn.remotePort,
      },
      { silent: true },
    );
    if (res?.success) {
      toast.success(t('taskManager.toastConnClosed'));
      void fetchConnections();
    } else {
      toast.error(res?.error || t('taskManager.toastActionFailed'));
    }
  }, [fetchConnections, t]);

  const handleBrowseLockTarget = useCallback(async (folder: boolean) => {
    const res = await bridgeRequest<{ success?: boolean; path?: string }>(
      'system.browseFileLocksmithTarget',
      { folder },
      { silent: true },
    );
    if (res?.success && res.path) {
      setLockPath(res.path);
    }
  }, []);

  const handleScanLocks = useCallback(async (target?: string) => {
    const pathToScan = (target ?? lockPath).trim();
    if (!pathToScan) return;
    setScanningLocks(true);
    try {
      const res = await bridgeRequest<FileLockScanResponse>(
        'taskManager.scanFileLocks',
        { path: pathToScan },
        { silent: true },
      );
      setLockScan(res);
    } finally {
      setScanningLocks(false);
    }
  }, [lockPath]);

  const handleRestartExplorer = useCallback(async () => {
    const res = await bridgeRequest<{ success?: boolean; error?: string }>(
      'taskManager.restartExplorer',
      undefined,
      { silent: true },
    );
    if (res?.success) {
      toast.success(t('taskManager.toastExplorerRestarted'));
    } else {
      toast.error(res?.error || t('taskManager.toastActionFailed'));
    }
  }, [t]);

  // Filtered & sorted processes
  const filteredProcesses = useMemo(() => {
    const list = snapshot?.processes ?? [];
    const q = searchQuery.trim().toLowerCase();
    const matched = q
      ? list.filter((p) =>
          p.name.toLowerCase().includes(q) ||
          p.displayName.toLowerCase().includes(q) ||
          p.windowTitle.toLowerCase().includes(q) ||
          String(p.pid).includes(q))
      : list.slice();
    matched.sort((a, b) => compareProcesses(a, b, sortField, sortDesc));
    return matched;
  }, [snapshot?.processes, searchQuery, sortField, sortDesc]);

  const groupedProcesses = useMemo(() => {
    const groups = buildAppGroups(filteredProcesses, sortField, sortDesc);
    const apps: ProcessAppGroup[] = [];
    const background: ProcessAppGroup[] = [];
    const windows: ProcessAppGroup[] = [];
    for (const g of groups) {
      if (g.category === 'app') apps.push(g);
      else if (g.category === 'windows') windows.push(g);
      else background.push(g);
    }
    return [
      { key: 'app', label: t('taskManager.groupApps'), items: apps },
      { key: 'background', label: t('taskManager.groupBackground'), items: background },
      { key: 'windows', label: t('taskManager.groupWindows'), items: windows },
    ].filter((g) => g.items.length > 0);
  }, [filteredProcesses, sortField, sortDesc, t]);

  const treeRows = useMemo(
    () => buildProcessTreeRows(filteredProcesses, sortField, sortDesc, collapsedPids),
    [filteredProcesses, sortField, sortDesc, collapsedPids],
  );

  // 统一扁平化进程展示行，供虚拟滚动仅渲染可视区 ~25 行 DOM
  type FlatProcDisplayRow =
    | { kind: 'group'; key: string; label: string; count: number }
    | { kind: 'app_group'; group: ProcessAppGroup }
    | { kind: 'proc'; process: TaskProcessEntry; depth: number; hasChildren: boolean; isChild?: boolean };

  const hasSearchFilter = searchQuery.trim().length > 0;

  const displayProcessRows = useMemo<FlatProcDisplayRow[]>(() => {
    if (viewMode === 'grouped') {
      const rows: FlatProcDisplayRow[] = [];
      for (const cat of groupedProcesses) {
        rows.push({ kind: 'group', key: cat.key, label: cat.label, count: cat.items.length });
        for (const appGroup of cat.items) {
          if (appGroup.members.length === 1) {
            rows.push({ kind: 'proc', process: appGroup.primary, depth: 0, hasChildren: false });
          } else {
            rows.push({ kind: 'app_group', group: appGroup });
            if (hasSearchFilter || expandedAppGroups.has(appGroup.key)) {
              for (const member of appGroup.members) {
                rows.push({
                  kind: 'proc',
                  process: member,
                  depth: 1,
                  hasChildren: false,
                  isChild: true,
                });
              }
            }
          }
        }
      }
      return rows;
    }
    if (viewMode === 'tree') {
      return treeRows.map((r) => ({
        kind: 'proc' as const,
        process: r.process,
        depth: r.depth,
        hasChildren: r.hasChildren,
      }));
    }
    return filteredProcesses.map((p) => ({
      kind: 'proc' as const,
      process: p,
      depth: 0,
      hasChildren: false,
    }));
  }, [viewMode, groupedProcesses, treeRows, filteredProcesses, expandedAppGroups, hasSearchFilter]);

  const procVirtual = useVirtualRows(
    procScrollRef,
    displayProcessRows.length,
    36,
    8,
    activeTab === 'processes' ? `proc-${viewMode}` : 'hidden',
  );
  const visibleProcessRows = useMemo(
    () => displayProcessRows.slice(procVirtual.startIndex, procVirtual.endIndex),
    [displayProcessRows, procVirtual.startIndex, procVirtual.endIndex],
  );

  useEffect(() => {
    if (activeTab !== 'processes') return;
    const missingItems: Array<{ key: string; ext: string; isDirectory: boolean; path: string }> = [];
    const seen = new Set<string>();
    for (const row of visibleProcessRows) {
      if (missingItems.length >= PROC_ICON_BATCH_MAX) break;
      if (row.kind === 'group') continue;
      const targetProc = row.kind === 'app_group' ? row.group.primary : row.process;
      const rawPath = targetProc.exePath?.trim();
      if (!rawPath) continue;
      const key = `path:${normalizeProcessIconKey(rawPath)}`;
      if (
        iconCacheRef.current.has(key) ||
        inFlightIconsRef.current.has(key) ||
        seen.has(key)
      ) {
        continue;
      }
      seen.add(key);
      missingItems.push({ key, ext: '.exe', isDirectory: false, path: rawPath });
    }
    if (missingItems.length === 0) return;

    const timer = window.setTimeout(() => {
      const batch = missingItems.filter(
        (item) => !iconCacheRef.current.has(item.key) && !inFlightIconsRef.current.has(item.key),
      );
      if (batch.length === 0) return;
      for (const item of batch) inFlightIconsRef.current.add(item.key);
      void bridgeRequest<{ success?: boolean; icons?: Record<string, string> }>(
        'search.batchGetIcons',
        { items: batch },
        { silent: true },
      )
        .then((resp) => {
          if (!resp?.success || !resp.icons) return;
          let changed = false;
          let evicted = false;
          for (const item of batch) {
            if (!Object.prototype.hasOwnProperty.call(resp.icons, item.key)) continue;
            const val = resp.icons[item.key] || '';
            if (iconCacheRef.current.size >= MAX_PROC_ICON_CACHE) {
              const oldestKey = iconCacheRef.current.keys().next().value;
              if (oldestKey !== undefined) {
                iconCacheRef.current.delete(oldestKey);
                evicted = true;
              }
            }
            iconCacheRef.current.set(item.key, val);
            changed = true;
          }
          if (changed) {
            if (evicted) {
              setProcIcons(Object.fromEntries(iconCacheRef.current));
            } else {
              const updates: Record<string, string> = {};
              for (const item of batch) {
                const hit = iconCacheRef.current.get(item.key);
                if (hit !== undefined) updates[item.key] = hit;
              }
              setProcIcons((prev) => ({ ...prev, ...updates }));
            }
          }
        })
        .catch(() => {
          // Search plugin disabled or transient IPC error; fall back to vector glyph silently
        })
        .finally(() => {
          for (const item of batch) inFlightIconsRef.current.delete(item.key);
        });
    }, 40);

    return () => window.clearTimeout(timer);
  }, [activeTab, visibleProcessRows]);

  const filteredConnections = useMemo(() => {
    const q = connSearch.trim().toLowerCase();
    return connections.filter((c) => {
      if (connProtoFilter === 'TCP' && !c.protocol.startsWith('TCP')) return false;
      if (connProtoFilter === 'UDP' && !c.protocol.startsWith('UDP')) return false;
      if (!q) return true;
      return (
        c.processName.toLowerCase().includes(q) ||
        String(c.pid).includes(q) ||
        String(c.localPort).includes(q) ||
        String(c.remotePort).includes(q) ||
        c.localAddr.toLowerCase().includes(q) ||
        c.remoteAddr.toLowerCase().includes(q) ||
        c.state.toLowerCase().includes(q)
      );
    });
  }, [connections, connProtoFilter, connSearch]);

  const connVirtual = useVirtualRows(
    connScrollRef,
    filteredConnections.length,
    36,
    8,
    activeTab === 'connections' ? 'conn-active' : 'hidden',
  );
  const visibleConnections = useMemo(
    () => filteredConnections.slice(connVirtual.startIndex, connVirtual.endIndex),
    [filteredConnections, connVirtual.startIndex, connVirtual.endIndex],
  );

  const handleSortClick = (field: ProcessSortField) => {
    if (sortField === field) {
      setSortDesc((prev) => !prev);
    } else {
      setSortField(field);
      setSortDesc(field !== 'name' && field !== 'pid');
    }
  };

  const handleRowSelect = (pid: number, e: ReactMouseEvent) => {
    setSelectedPids((prev) => {
      const next = new Set(prev);
      if (e.ctrlKey || e.metaKey) {
        if (next.has(pid)) next.delete(pid);
        else next.add(pid);
      } else {
        next.clear();
        next.add(pid);
      }
      return next;
    });
  };

  const handleRowContextMenu = (proc: TaskProcessEntry, e: ReactMouseEvent) => {
    e.preventDefault();
    if (!selectedPids.has(proc.pid)) {
      setSelectedPids(new Set([proc.pid]));
    }
    const menuW = 224;
    const menuH = 340;
    const x = Math.min(e.clientX, window.innerWidth - menuW - 8);
    const y = Math.min(e.clientY, window.innerHeight - menuH - 8);
    setContextMenu({ x: Math.max(8, x), y: Math.max(8, y), process: proc });
  };

  const perf = snapshot?.performance;
  const maxDiskRate = Math.max(
    1024 * 1024,
    ...history.diskRead,
    ...history.diskWrite,
  );
  const maxNetRate = Math.max(
    128 * 1024,
    ...history.netRecv,
    ...history.netSend,
  );

  const toggleAppGroup = (key: string) => {
    setExpandedAppGroups((prev) => {
      const next = new Set(prev);
      if (next.has(key)) next.delete(key);
      else next.add(key);
      return next;
    });
  };

  const handleAppGroupSelect = (group: ProcessAppGroup, e: ReactMouseEvent) => {
    const memberPids = group.members.map((m) => m.pid);
    setSelectedPids((prev) => {
      const next = new Set(prev);
      if (e.ctrlKey || e.metaKey) {
        const allSelected = memberPids.every((pid) => next.has(pid));
        for (const pid of memberPids) {
          if (allSelected) next.delete(pid);
          else next.add(pid);
        }
      } else {
        next.clear();
        for (const pid of memberPids) next.add(pid);
      }
      return next;
    });
  };

  const handleAppGroupContextMenu = (group: ProcessAppGroup, e: ReactMouseEvent) => {
    e.preventDefault();
    const memberPids = group.members.map((m) => m.pid);
    const anySelected = memberPids.some((pid) => selectedPids.has(pid));
    if (!anySelected) {
      setSelectedPids(new Set(memberPids));
    }
    const menuW = 224;
    const menuH = 340;
    const x = Math.min(e.clientX, window.innerWidth - menuW - 8);
    const y = Math.min(e.clientY, window.innerHeight - menuH - 8);
    setContextMenu({ x: Math.max(8, x), y: Math.max(8, y), process: group.primary });
  };

  const renderAppGroupRow = (group: ProcessAppGroup) => {
    const isExpanded = hasSearchFilter || expandedAppGroups.has(group.key);
    const isSelected = group.members.every((m) => selectedPids.has(m.pid));
    const diskRate = group.totalDiskReadBps + group.totalDiskWriteBps;
    const cpuClass = group.totalCpuPercent >= 50 ? 'tm-usage-hot' : group.totalCpuPercent >= 15 ? 'tm-usage-warm' : '';
    const memClass = group.totalWorkingSetBytes >= 2 * 1024 * 1024 * 1024 ? 'tm-usage-hot' : group.totalWorkingSetBytes >= 768 * 1024 * 1024 ? 'tm-usage-warm' : '';
    const diskClass = diskRate >= 50 * 1024 * 1024 ? 'tm-usage-hot' : diskRate >= 5 * 1024 * 1024 ? 'tm-usage-warm' : '';
    const gpuClass = group.totalGpuPercent >= 50 ? 'tm-usage-hot' : group.totalGpuPercent >= 15 ? 'tm-usage-warm' : '';
    const priority = group.uniformPriority;
    const priorityClass =
      priority === 'realtime' || priority === 'high' || priority === 'above_normal'
        ? 'tm-priority-cell tm-priority-cell--high'
        : priority === 'below_normal' || priority === 'idle'
          ? 'tm-priority-cell tm-priority-cell--low'
          : 'tm-priority-cell';
    const iconKey = group.exePath ? `path:${normalizeProcessIconKey(group.exePath)}` : '';
    const iconSrc = iconKey ? procIcons[iconKey] : '';

    return (
      <tr
        key={`app-${group.key}`}
        className={isSelected ? 'tm-row--selected' : ''}
        onClick={(e) => handleAppGroupSelect(group, e)}
        onDoubleClick={() => toggleAppGroup(group.key)}
        onContextMenu={(e) => handleAppGroupContextMenu(group, e)}
      >
        <td>
          <div className="tm-proc-name-cell">
            <button
              type="button"
              className="tm-tree-toggle"
              onClick={(ev) => {
                ev.stopPropagation();
                toggleAppGroup(group.key);
              }}
              aria-label={t('taskManager.toggleBranch')}
              aria-expanded={isExpanded}
            >
              {isExpanded ? <ChevronDown size={14} /> : <ChevronRight size={14} />}
            </button>
            <span className="tm-proc-icon-wrap" aria-hidden="true">
              {iconSrc ? (
                <img src={iconSrc} alt="" className="tm-proc-icon-img" decoding="async" draggable={false} />
              ) : group.category === 'windows' ? (
                <Cpu size={14} className="tm-proc-icon-fallback" />
              ) : (
                <AppWindow size={14} className="tm-proc-icon-fallback" />
              )}
            </span>
            <span className="tm-proc-title" title={group.exePath || group.name}>
              {group.displayName}
            </span>
            <span className="tm-app-group-count">{group.members.length}</span>
            {group.primary.windowTitle && (
              <span className="tm-proc-sub" title={group.primary.windowTitle}>
                {group.primary.windowTitle}
              </span>
            )}
            {group.allEfficiencyMode && (
              <span className="tm-eco-badge" title={t('taskManager.efficiencyMode')}>
                <Leaf size={12} />
                {t('taskManager.ecoShort')}
              </span>
            )}
            {group.hasCritical && (
              <span className="tm-risk-badge" title={t('taskManager.criticalSystem')}>
                <Shield size={12} />
              </span>
            )}
          </div>
        </td>
        <td className="tm-td-mono tm-td-num" />
        <td className={`tm-td-mono tm-td-num ${cpuClass}`}>{group.totalCpuPercent.toFixed(1)}%</td>
        <td className={`tm-td-mono tm-td-num ${memClass}`}>{formatBytes(group.totalWorkingSetBytes)}</td>
        <td className={`tm-td-mono tm-td-num ${diskClass}`}>{formatRate(diskRate)}</td>
        <td className={`tm-td-mono tm-td-num ${gpuClass}`}>{group.totalGpuPercent.toFixed(1)}%</td>
        <td className={priorityClass}>{priority ? t(`taskManager.priority.${priority}` as never) : '—'}</td>
      </tr>
    );
  };

  const renderProcessRow = (proc: TaskProcessEntry, depth = 0, hasChildren = false, isChild = false) => {
    const isSelected = selectedPids.has(proc.pid);
    const isCollapsed = collapsedPids.has(proc.pid);
    const diskRate = proc.ioReadBytesPerSec + proc.ioWriteBytesPerSec;
    const gpuPct = proc.gpuPercent ?? 0;
    const cpuClass = proc.cpuPercent >= 50 ? 'tm-usage-hot' : proc.cpuPercent >= 15 ? 'tm-usage-warm' : '';
    const memClass = proc.workingSetBytes >= 2 * 1024 * 1024 * 1024 ? 'tm-usage-hot' : proc.workingSetBytes >= 768 * 1024 * 1024 ? 'tm-usage-warm' : '';
    const diskClass = diskRate >= 50 * 1024 * 1024 ? 'tm-usage-hot' : diskRate >= 5 * 1024 * 1024 ? 'tm-usage-warm' : '';
    const gpuClass = gpuPct >= 50 ? 'tm-usage-hot' : gpuPct >= 15 ? 'tm-usage-warm' : '';
    const priorityClass =
      proc.priority === 'realtime' || proc.priority === 'high' || proc.priority === 'above_normal'
        ? 'tm-priority-cell tm-priority-cell--high'
        : proc.priority === 'below_normal' || proc.priority === 'idle'
          ? 'tm-priority-cell tm-priority-cell--low'
          : 'tm-priority-cell';
    const iconKey = proc.exePath ? `path:${normalizeProcessIconKey(proc.exePath)}` : '';
    const iconSrc = iconKey ? procIcons[iconKey] : '';
    const rowClass = `${isChild ? 'tm-row--child ' : ''}${isSelected ? 'tm-row--selected' : ''}`.trim();

    return (
      <tr
        key={proc.pid}
        className={rowClass}
        onClick={(e) => handleRowSelect(proc.pid, e)}
        onContextMenu={(e) => handleRowContextMenu(proc, e)}
      >
        <td>
          <div className="tm-proc-name-cell" style={{ paddingLeft: `${depth * 18}px` }}>
            {(viewMode === 'tree' || (viewMode === 'grouped' && depth === 0)) && (
              viewMode === 'tree' && hasChildren ? (
                <button
                  type="button"
                  className="tm-tree-toggle"
                  onClick={(ev) => {
                    ev.stopPropagation();
                    setCollapsedPids((prev) => {
                      const next = new Set(prev);
                      if (next.has(proc.pid)) next.delete(proc.pid);
                      else next.add(proc.pid);
                      return next;
                    });
                  }}
                  aria-label={t('taskManager.toggleBranch')}
                >
                  {isCollapsed ? <ChevronRight size={14} /> : <ChevronDown size={14} />}
                </button>
              ) : (
                <span style={{ width: '20px', flexShrink: 0 }} />
              )
            )}
            <span className="tm-proc-icon-wrap" aria-hidden="true">
              {iconSrc ? (
                <img src={iconSrc} alt="" className="tm-proc-icon-img" decoding="async" draggable={false} />
              ) : proc.category === 'windows' ? (
                <Cpu size={14} className="tm-proc-icon-fallback" />
              ) : (
                <AppWindow size={14} className="tm-proc-icon-fallback" />
              )}
            </span>
            <span className="tm-proc-title" title={proc.exePath || proc.name}>
              {proc.displayName}
            </span>
            {proc.windowTitle && (
              <span className="tm-proc-sub" title={proc.windowTitle}>
                {proc.windowTitle}
              </span>
            )}
            {proc.efficiencyMode && (
              <span className="tm-eco-badge" title={t('taskManager.efficiencyMode')}>
                <Leaf size={12} />
                {t('taskManager.ecoShort')}
              </span>
            )}
            {proc.risk === 'critical' && (
              <span className="tm-risk-badge" title={t('taskManager.criticalSystem')}>
                <Shield size={12} />
              </span>
            )}
          </div>
        </td>
        <td className="tm-td-mono tm-td-num">{proc.pid}</td>
        <td className={`tm-td-mono tm-td-num ${cpuClass}`}>{proc.cpuPercent.toFixed(1)}%</td>
        <td className={`tm-td-mono tm-td-num ${memClass}`}>{formatBytes(proc.workingSetBytes)}</td>
        <td className={`tm-td-mono tm-td-num ${diskClass}`}>{formatRate(diskRate)}</td>
        <td className={`tm-td-mono tm-td-num ${gpuClass}`}>{gpuPct.toFixed(1)}%</td>
        <td className={priorityClass}>{t(`taskManager.priority.${proc.priority}` as never)}</td>
      </tr>
    );
  };

  return (
    <div className={`app tm-shell ${sidebarCollapsed ? 'tm-shell--collapsed' : ''}`}>
      <AppToaster theme={theme} />
      <WindowResizeHandles method="taskManager.startResize" showMaximizedCheck={false} />

      {/* ── 与设置页 100% 同源的通顶无缝标题栏 ── */}
      <header
        className="titlebar"
        onMouseDown={(e) => {
          if (e.button === 0 && (e.target as HTMLElement).closest('button, input') === null) {
            void bridgeRequest('taskManager.dragMove', undefined, { silent: true });
          }
        }}
        onDoubleClick={(e) => {
          if ((e.target as HTMLElement).closest('button, input') === null) {
            void bridgeRequest('taskManager.toggleMaximizeWindow', undefined, { silent: true });
          }
        }}
        onContextMenu={(e) => {
          if ((e.target as HTMLElement).closest('button, input') === null) {
            e.preventDefault();
            void bridgeRequest('taskManager.showSystemMenu', { x: e.screenX, y: e.screenY }, { silent: true });
          }
        }}
      >
        <div className={`titlebar__brand tm-brand ${sidebarCollapsed ? 'tm-brand--collapsed' : ''}`}>
          <div className="tm-brand-badge">
            <Activity size={14} />
          </div>
          {!sidebarCollapsed && (
            <>
              <span className="titlebar__title">{t('taskManager.windowTitle')}</span>
              {snapshot?.isElevated && (
                <span className="titlebar__admin-badge">
                  {t('taskManager.adminBadge')}
                </span>
              )}
            </>
          )}
        </div>

        <div className="titlebar__drag-region tm-drag-row">
          <button
            type="button"
            className="titlebar__pill-btn tm-sidebar-toggle"
            onClick={toggleSidebar}
            title={sidebarCollapsed ? t('taskManager.expandSidebar') : t('taskManager.collapseSidebar')}
            aria-label={sidebarCollapsed ? t('taskManager.expandSidebar') : t('taskManager.collapseSidebar')}
          >
            {sidebarCollapsed ? (
              <PanelLeftOpen size={15} className="titlebar__pill-icon" />
            ) : (
              <PanelLeftClose size={15} className="titlebar__pill-icon" />
            )}
          </button>
          {paused && (
            <span className="tm-paused-pill">
              <Pause size={12} />
              {ctrlPaused ? t('taskManager.pausedByCtrl') : t('taskManager.paused')}
            </span>
          )}
        </div>

        <div className="titlebar__quick-actions">
          <button
            type="button"
            className="titlebar__pill-btn tm-title-btn"
            onClick={() => setRunTaskOpen(true)}
            title={t('taskManager.runNewTask')}
            aria-label={t('taskManager.runNewTask')}
          >
            <Terminal size={14} className="titlebar__pill-icon" />
            <span className="titlebar__pill-text">{t('taskManager.runNewTask')}</span>
          </button>
          <button
            type="button"
            className={`titlebar__pill-btn tm-title-btn tm-title-pause ${manualPaused ? 'titlebar__pill-btn--active' : ''}`}
            onClick={() => setManualPaused((p) => !p)}
            title={manualPaused ? t('taskManager.resumeRefresh') : t('taskManager.pauseRefresh')}
            aria-label={manualPaused ? t('taskManager.resumeRefresh') : t('taskManager.pauseRefresh')}
          >
            {manualPaused ? <Play size={14} className="titlebar__pill-icon" /> : <Pause size={14} className="titlebar__pill-icon" />}
          </button>
        </div>

        <div className="titlebar__controls">
          <button
            type="button"
            className="titlebar__btn"
            onClick={() => void bridgeRequest('taskManager.minimizeWindow', undefined, { silent: true })}
            aria-label={t('taskManager.minimize')}
          >
            <Minus size={14} />
          </button>
          <button
            type="button"
            className="titlebar__btn"
            onClick={() => {
              void bridgeRequest<{ isMaximized?: boolean }>('taskManager.toggleMaximizeWindow', undefined, { silent: true })
                .then((res) => {
                  if (res && typeof res.isMaximized === 'boolean') {
                    setIsMaximized(res.isMaximized);
                  }
                });
            }}
            title={isMaximized ? t('taskManager.restore') : t('taskManager.maximize')}
            aria-label={isMaximized ? t('taskManager.restore') : t('taskManager.maximize')}
          >
            {isMaximized ? (
              <Copy size={11} strokeWidth={1.8} style={{ transform: 'rotate(90deg)' }} />
            ) : (
              <Square size={12} />
            )}
          </button>
          <button
            type="button"
            className="titlebar__btn titlebar__btn--close"
            onClick={() => void bridgeRequest('taskManager.closeWindow', undefined, { silent: true })}
            aria-label={t('taskManager.close')}
          >
            <X size={15} />
          </button>
        </div>
      </header>

      {/* ── 与设置页 100% 同源的左侧液态玻璃侧边栏 + 右侧折射画布 ── */}
      <div className="app__body">
        <aside className={`sidebar tm-sidebar ${sidebarCollapsed ? 'tm-sidebar--collapsed' : ''}`} aria-label={t('taskManager.windowTitle')}>
          <nav className="sidebar__nav">
            <button
              type="button"
              className={`sidebar__item ${activeTab === 'processes' ? 'sidebar__item--active' : ''}`}
              onClick={() => setActiveTab('processes')}
              title={t('taskManager.tabProcesses')}
            >
              <span className="sidebar__item-icon"><Layers size={16} /></span>
              {!sidebarCollapsed && <span className="sidebar__item-label">{t('taskManager.tabProcesses')}</span>}
            </button>
            <button
              type="button"
              className={`sidebar__item ${activeTab === 'performance' ? 'sidebar__item--active' : ''}`}
              onClick={() => setActiveTab('performance')}
              title={t('taskManager.tabPerformance')}
            >
              <span className="sidebar__item-icon"><Cpu size={16} /></span>
              {!sidebarCollapsed && <span className="sidebar__item-label">{t('taskManager.tabPerformance')}</span>}
            </button>
            <button
              type="button"
              className={`sidebar__item ${activeTab === 'history' ? 'sidebar__item--active' : ''}`}
              onClick={() => setActiveTab('history')}
              title={t('taskManager.tabHistory')}
            >
              <span className="sidebar__item-icon"><Clock size={16} /></span>
              {!sidebarCollapsed && <span className="sidebar__item-label">{t('taskManager.tabHistory')}</span>}
            </button>

            <div className="sidebar__divider" />

            <button
              type="button"
              className={`sidebar__item ${activeTab === 'connections' ? 'sidebar__item--active' : ''}`}
              onClick={() => setActiveTab('connections')}
              title={t('taskManager.tabConnections')}
            >
              <span className="sidebar__item-icon"><Network size={16} /></span>
              {!sidebarCollapsed && <span className="sidebar__item-label">{t('taskManager.tabConnections')}</span>}
            </button>
            <button
              type="button"
              className={`sidebar__item ${activeTab === 'services' ? 'sidebar__item--active' : ''}`}
              onClick={() => setActiveTab('services')}
              title={t('taskManager.tabServices')}
            >
              <span className="sidebar__item-icon"><Server size={16} /></span>
              {!sidebarCollapsed && <span className="sidebar__item-label">{t('taskManager.tabServices')}</span>}
            </button>
            <button
              type="button"
              className={`sidebar__item ${activeTab === 'startup' ? 'sidebar__item--active' : ''}`}
              onClick={() => setActiveTab('startup')}
              title={t('taskManager.tabStartup')}
            >
              <span className="sidebar__item-icon"><Power size={16} /></span>
              {!sidebarCollapsed && <span className="sidebar__item-label">{t('taskManager.tabStartup')}</span>}
            </button>
            <button
              type="button"
              className={`sidebar__item ${activeTab === 'locks' ? 'sidebar__item--active' : ''}`}
              onClick={() => setActiveTab('locks')}
              title={t('taskManager.tabLocks')}
            >
              <span className="sidebar__item-icon"><LockOpen size={16} /></span>
              {!sidebarCollapsed && <span className="sidebar__item-label">{t('taskManager.tabLocks')}</span>}
            </button>
          </nav>

          {activeTab !== 'processes' && activeTab !== 'performance' && (
            <div className={`tm-sidebar-footer ${sidebarCollapsed ? 'tm-sidebar-footer--collapsed' : ''}`}>
              <button
                type="button"
                className="tm-sidebar-stat"
                onClick={() => { setPerfCategory('cpu'); setActiveTab('performance'); }}
                title={`${t('taskManager.cpu')}: ${(perf?.cpu.usagePct ?? 0).toFixed(1)}%`}
                aria-label={`${t('taskManager.cpu')}: ${(perf?.cpu.usagePct ?? 0).toFixed(1)}%`}
              >
                <div className="tm-sidebar-stat-head">
                  <span className="tm-sidebar-stat-label">
                    <Cpu size={13} className="tm-sidebar-stat-icon tm-sidebar-stat-icon--cpu" />
                    {!sidebarCollapsed && <span>{t('taskManager.cpu')}</span>}
                  </span>
                  <span className="tm-td-mono">{(perf?.cpu.usagePct ?? 0).toFixed(1)}%</span>
                </div>
                <div className="tm-sidebar-bar">
                  <div
                    className="tm-sidebar-bar-fill"
                    style={{ width: `${Math.min(100, perf?.cpu.usagePct ?? 0)}%` }}
                  />
                </div>
              </button>
              <button
                type="button"
                className="tm-sidebar-stat"
                onClick={() => { setPerfCategory('memory'); setActiveTab('performance'); }}
                title={`${t('taskManager.memory')}: ${(perf?.memory.usagePct ?? 0).toFixed(1)}%`}
                aria-label={`${t('taskManager.memory')}: ${(perf?.memory.usagePct ?? 0).toFixed(1)}%`}
              >
                <div className="tm-sidebar-stat-head">
                  <span className="tm-sidebar-stat-label">
                    <MemoryStick size={13} className="tm-sidebar-stat-icon tm-sidebar-stat-icon--mem" />
                    {!sidebarCollapsed && <span>{t('taskManager.memory')}</span>}
                  </span>
                  <span className="tm-td-mono">{(perf?.memory.usagePct ?? 0).toFixed(1)}%</span>
                </div>
                <div className="tm-sidebar-bar">
                  <div
                    className="tm-sidebar-bar-fill tm-sidebar-bar-fill--mem"
                    style={{ width: `${Math.min(100, perf?.memory.usagePct ?? 0)}%` }}
                  />
                </div>
              </button>
            </div>
          )}
        </aside>

        <main className="app__main tm-body">
        {/* ══ 1. 进程管理视图 ══════════════════════════════════════════════════ */}
        {activeTab === 'processes' && (
          <>
            <section className="tm-spark-strip">
              <div
                className="tm-spark-card"
                onClick={() => { setPerfCategory('cpu'); setActiveTab('performance'); }}
              >
                <div className="tm-spark-head">
                  <span className="tm-spark-label"><Cpu size={14} className="tm-spark-icon--cpu" />{t('taskManager.cpu')}</span>
                  <span className="tm-spark-value">{(perf?.cpu.usagePct ?? 0).toFixed(1)}%</span>
                </div>
                <SparklineChart values={history.cpu} height={36} showGrid={false} colorVar="var(--tm-chart-cpu)" />
                <span className="tm-spark-sub">
                  {perf ? `${(perf.cpu.currentMhz / 1000).toFixed(2)} GHz · ${perf.cpu.logicalCores}T` : '--'}
                </span>
              </div>

              <div
                className="tm-spark-card"
                onClick={() => { setPerfCategory('memory'); setActiveTab('performance'); }}
              >
                <div className="tm-spark-head">
                  <span className="tm-spark-label"><MemoryStick size={14} className="tm-spark-icon--mem" />{t('taskManager.memory')}</span>
                  <span className="tm-spark-value">{(perf?.memory.usagePct ?? 0).toFixed(1)}%</span>
                </div>
                <SparklineChart values={history.memory} height={36} showGrid={false} colorVar="var(--tm-chart-mem)" />
                <span className="tm-spark-sub">
                  {perf ? `${formatBytes(perf.memory.usedBytes)} / ${formatBytes(perf.memory.totalBytes)}` : '--'}
                </span>
              </div>

              <div
                className="tm-spark-card"
                onClick={() => { setPerfCategory('disk'); setActiveTab('performance'); }}
              >
                <div className="tm-spark-head">
                  <span className="tm-spark-label"><HardDrive size={14} className="tm-spark-icon--disk" />{t('taskManager.disk')}</span>
                  <span className="tm-spark-value">{(perf?.disk.activeTimePct ?? 0).toFixed(1)}%</span>
                </div>
                <SparklineChart
                  values={history.diskRead}
                  secondaryValues={history.diskWrite}
                  maxValue={maxDiskRate}
                  height={36}
                  showGrid={false}
                  colorVar="var(--tm-chart-disk-read)"
                  secondaryColorVar="var(--tm-chart-disk-write)"
                />
                <span className="tm-spark-sub-row">
                  <span className="tm-spark-legend-item" title={t('taskManager.readSpeed')}>
                    <span className="tm-legend-dot tm-legend-dot--sm tm-legend-dot--read" />
                    {perf ? formatRate(perf.disk.readBytesPerSec) : '--'}
                  </span>
                  <span className="tm-spark-legend-item" title={t('taskManager.writeSpeed')}>
                    <span className="tm-legend-dot tm-legend-dot--sm tm-legend-dot--write" />
                    {perf ? formatRate(perf.disk.writeBytesPerSec) : '--'}
                  </span>
                </span>
              </div>

              <div
                className="tm-spark-card"
                onClick={() => { setPerfCategory('network'); setActiveTab('performance'); }}
              >
                <div className="tm-spark-head">
                  <span className="tm-spark-label"><Network size={14} className="tm-spark-icon--net" />{t('taskManager.network')}</span>
                  <span className="tm-spark-value tm-spark-value--with-dot" title={t('taskManager.receiveRate')}>
                    <span className="tm-legend-dot tm-legend-dot--sm tm-legend-dot--recv" />
                    {formatRate(perf?.network.recvBytesPerSec ?? 0)}
                  </span>
                </div>
                <SparklineChart
                  values={history.netRecv}
                  secondaryValues={history.netSend}
                  maxValue={maxNetRate}
                  height={36}
                  showGrid={false}
                  colorVar="var(--tm-chart-net-recv)"
                  secondaryColorVar="var(--tm-chart-net-send)"
                />
                <span className="tm-spark-sub-row">
                  <span className="tm-spark-legend-item" title={t('taskManager.sendRate')}>
                    <span className="tm-legend-dot tm-legend-dot--sm tm-legend-dot--send" />
                    {perf ? `${t('taskManager.sendShort')} ${formatRate(perf.network.sendBytesPerSec)}` : '--'}
                  </span>
                </span>
              </div>
            </section>

            <section className="tm-toolbar">
              <div className="tm-toolbar-group">
                <div className="tm-search-box">
                  <Search size={15} />
                  <input
                    ref={searchInputRef}
                    className="tm-search-input"
                    value={searchQuery}
                    onChange={(e) => setSearchQuery(e.target.value)}
                    placeholder={t('taskManager.searchProcessPlaceholder').replace(/\s*[（(]Ctrl\+F[）)]\s*$/i, '')}
                  />
                  {searchQuery ? (
                    <button
                      type="button"
                      className="tm-tree-toggle"
                      onClick={() => setSearchQuery('')}
                      aria-label={t('taskManager.clearSearch')}
                    >
                      <X size={14} />
                    </button>
                  ) : (
                    <kbd className="tm-search-kbd" aria-hidden="true">Ctrl+F</kbd>
                  )}
                </div>

                <div className="tm-segmented">
                  <button
                    type="button"
                    className={`tm-seg-btn ${viewMode === 'grouped' ? 'tm-seg-btn--active' : ''}`}
                    onClick={() => setViewMode('grouped')}
                  >
                    <Layers size={14} />
                    {t('taskManager.viewGrouped')}
                  </button>
                  <button
                    type="button"
                    className={`tm-seg-btn ${viewMode === 'tree' ? 'tm-seg-btn--active' : ''}`}
                    onClick={() => setViewMode('tree')}
                  >
                    <GitBranch size={14} />
                    {t('taskManager.viewTree')}
                  </button>
                  <button
                    type="button"
                    className={`tm-seg-btn ${viewMode === 'flat' ? 'tm-seg-btn--active' : ''}`}
                    onClick={() => setViewMode('flat')}
                  >
                    <List size={14} />
                    {t('taskManager.viewFlat')}
                  </button>
                </div>
              </div>

              <div className="tm-toolbar-group">
                <button
                  type="button"
                  className="tm-action-btn tm-action-btn--danger"
                  disabled={selectedPids.size === 0}
                  onClick={() => void handleTerminate(Array.from(selectedPids), false)}
                >
                  <Trash2 size={14} />
                  {selectedPids.size > 1
                    ? t('taskManager.endSelectedCount', { count: selectedPids.size })
                    : t('taskManager.endTask')}
                </button>
                <button
                  type="button"
                  className="tm-action-btn"
                  disabled={selectedPids.size === 0}
                  onClick={() => void handleTerminate(Array.from(selectedPids), true)}
                >
                  <GitBranch size={14} />
                  {t('taskManager.endProcessTree')}
                </button>
              </div>
            </section>

            <section className="tm-table-panel">
              <div ref={procScrollRef} className="tm-table-scroll">
                <table className="tm-table">
                  <colgroup>
                    <col style={{ width: '41%' }} />
                    <col style={{ width: '7%' }} />
                    <col style={{ width: '8%' }} />
                    <col style={{ width: '11%' }} />
                    <col style={{ width: '12%' }} />
                    <col style={{ width: '8%' }} />
                    <col style={{ width: '13%' }} />
                  </colgroup>
                  <thead>
                    <tr>
                      <th className="tm-th-sortable" onClick={() => handleSortClick('name')}>
                        {t('taskManager.colName')} {sortField === 'name' ? (sortDesc ? '↓' : '↑') : ''}
                      </th>
                      <th className="tm-th-sortable tm-th-num" onClick={() => handleSortClick('pid')}>
                        PID {sortField === 'pid' ? (sortDesc ? '↓' : '↑') : ''}
                      </th>
                      <th className="tm-th-sortable tm-th-num" onClick={() => handleSortClick('cpu')}>
                        CPU {sortField === 'cpu' ? (sortDesc ? '↓' : '↑') : ''}
                      </th>
                      <th className="tm-th-sortable tm-th-num" onClick={() => handleSortClick('memory')}>
                        {t('taskManager.colMemory')} {sortField === 'memory' ? (sortDesc ? '↓' : '↑') : ''}
                      </th>
                      <th className="tm-th-sortable tm-th-num" onClick={() => handleSortClick('disk')}>
                        {t('taskManager.colDisk')} {sortField === 'disk' ? (sortDesc ? '↓' : '↑') : ''}
                      </th>
                      <th className="tm-th-sortable tm-th-num" onClick={() => handleSortClick('gpu')}>
                        GPU {sortField === 'gpu' ? (sortDesc ? '↓' : '↑') : ''}
                      </th>
                      <th>{t('taskManager.colPriority')}</th>
                    </tr>
                  </thead>
                  <tbody>
                    {procVirtual.topSpacerPx > 0 && (
                      <tr className="tm-virtual-spacer" aria-hidden="true">
                        <td colSpan={7} style={{ height: `${procVirtual.topSpacerPx}px`, padding: 0, border: 'none' }} />
                      </tr>
                    )}
                    {visibleProcessRows.map((row) =>
                      row.kind === 'group' ? (
                        <tr key={`grp-${row.key}`} className="tm-group-row">
                          <td colSpan={7}>
                            <span className="tm-group-label-wrap">
                              <span>{row.label}</span>
                              <span className="tm-group-count">{row.count}</span>
                            </span>
                          </td>
                        </tr>
                      ) : row.kind === 'app_group' ? (
                        renderAppGroupRow(row.group)
                      ) : (
                        renderProcessRow(row.process, row.depth, row.hasChildren, row.isChild)
                      ),
                    )}
                    {procVirtual.bottomSpacerPx > 0 && (
                      <tr className="tm-virtual-spacer" aria-hidden="true">
                        <td colSpan={7} style={{ height: `${procVirtual.bottomSpacerPx}px`, padding: 0, border: 'none' }} />
                      </tr>
                    )}
                  </tbody>
                </table>
              </div>
            </section>
          </>
        )}

        {/* ══ 2. 实时性能视图 ══════════════════════════════════════════════════ */}
        {activeTab === 'performance' && (
          <section className="tm-perf-layout">
            <aside className="tm-perf-sidebar">
              <button
                type="button"
                className={`tm-perf-item ${perfCategory === 'cpu' ? 'tm-perf-item--active' : ''}`}
                onClick={() => setPerfCategory('cpu')}
              >
                <div className="tm-spark-head">
                  <span className="tm-spark-label"><Cpu size={14} className="tm-spark-icon--cpu" />{t('taskManager.cpu')}</span>
                  <span className="tm-spark-value">{(perf?.cpu.usagePct ?? 0).toFixed(1)}%</span>
                </div>
                <SparklineChart values={history.cpu} height={40} showGrid={false} colorVar="var(--tm-chart-cpu)" />
                <span className="tm-spark-sub">{perf?.cpu.name || '--'}</span>
              </button>

              <button
                type="button"
                className={`tm-perf-item ${perfCategory === 'memory' ? 'tm-perf-item--active' : ''}`}
                onClick={() => setPerfCategory('memory')}
              >
                <div className="tm-spark-head">
                  <span className="tm-spark-label"><MemoryStick size={14} className="tm-spark-icon--mem" />{t('taskManager.memory')}</span>
                  <span className="tm-spark-value">{(perf?.memory.usagePct ?? 0).toFixed(1)}%</span>
                </div>
                <SparklineChart values={history.memory} height={40} showGrid={false} colorVar="var(--tm-chart-mem)" />
                <span className="tm-spark-sub">
                  {perf ? `${formatBytes(perf.memory.usedBytes)} / ${formatBytes(perf.memory.totalBytes)}` : '--'}
                </span>
              </button>

              <button
                type="button"
                className={`tm-perf-item ${perfCategory === 'disk' ? 'tm-perf-item--active' : ''}`}
                onClick={() => setPerfCategory('disk')}
              >
                <div className="tm-spark-head">
                  <span className="tm-spark-label"><HardDrive size={14} className="tm-spark-icon--disk" />{t('taskManager.disk')}</span>
                  <span className="tm-spark-value">{(perf?.disk.activeTimePct ?? 0).toFixed(1)}%</span>
                </div>
                <SparklineChart
                  values={history.diskRead}
                  secondaryValues={history.diskWrite}
                  maxValue={maxDiskRate}
                  height={40}
                  showGrid={false}
                  colorVar="var(--tm-chart-disk-read)"
                  secondaryColorVar="var(--tm-chart-disk-write)"
                />
                <span className="tm-spark-sub">
                  {perf ? `${formatRate(perf.disk.readBytesPerSec)} / ${formatRate(perf.disk.writeBytesPerSec)}` : '--'}
                </span>
              </button>

              <button
                type="button"
                className={`tm-perf-item ${perfCategory === 'network' ? 'tm-perf-item--active' : ''}`}
                onClick={() => setPerfCategory('network')}
              >
                <div className="tm-spark-head">
                  <span className="tm-spark-label"><Network size={14} className="tm-spark-icon--net" />{t('taskManager.network')}</span>
                  <span className="tm-spark-value">{formatRate(perf?.network.recvBytesPerSec ?? 0)}</span>
                </div>
                <SparklineChart
                  values={history.netRecv}
                  secondaryValues={history.netSend}
                  maxValue={maxNetRate}
                  height={40}
                  showGrid={false}
                  colorVar="var(--tm-chart-net-recv)"
                  secondaryColorVar="var(--tm-chart-net-send)"
                />
                <span className="tm-spark-sub">
                  {perf?.network.adapters[0]?.name || t('taskManager.noActiveAdapter')}
                </span>
              </button>

              <button
                type="button"
                className={`tm-perf-item ${perfCategory === 'gpu' ? 'tm-perf-item--active' : ''}`}
                onClick={() => setPerfCategory('gpu')}
              >
                <div className="tm-spark-head">
                  <span className="tm-spark-label"><Monitor size={14} className="tm-spark-icon--gpu" />GPU</span>
                  <span className="tm-spark-value">
                    {perf?.gpu.usageAvailable ? `${perf.gpu.usagePct.toFixed(1)}%` : '--'}
                    {perf?.gpu.tempAvailable ? ` · ${perf.gpu.tempC}°C` : ''}
                  </span>
                </div>
                <SparklineChart values={history.gpu} height={40} showGrid={false} colorVar="var(--tm-chart-gpu)" />
                <span className="tm-spark-sub">{perf?.gpu.name || '--'}</span>
              </button>
            </aside>

            <div className="tm-perf-detail">
              {perfCategory === 'cpu' && perf && (
                <>
                  <div className="tm-perf-header">
                    <div>
                      <div className="tm-perf-title">{t('taskManager.cpu')}</div>
                      <div className="tm-perf-subtitle">{perf.cpu.name}</div>
                    </div>
                    <div className="tm-segmented">
                      <button
                        type="button"
                        className={`tm-seg-btn ${!showPerCoreGrid ? 'tm-seg-btn--active' : ''}`}
                        onClick={() => setShowPerCoreGrid(false)}
                      >
                        {t('taskManager.overallUtilization')}
                      </button>
                      <button
                        type="button"
                        className={`tm-seg-btn ${showPerCoreGrid ? 'tm-seg-btn--active' : ''}`}
                        onClick={() => setShowPerCoreGrid(true)}
                      >
                        {t('taskManager.logicalProcessors')}
                      </button>
                    </div>
                  </div>

                  {!showPerCoreGrid ? (
                    <div className="tm-chart-frame tm-chart-frame--fill">
                      <div className="tm-chart-axis-head">
                        <span>{t('taskManager.utilization')}</span>
                        <span className="tm-td-mono">100%</span>
                      </div>
                      <div className="tm-chart-canvas-fill">
                        <SparklineChart values={history.cpu} fillContainer colorVar="var(--tm-chart-cpu)" />
                      </div>
                      <div className="tm-chart-axis-foot">
                        <span>60s</span>
                        <span>0</span>
                      </div>
                    </div>
                  ) : (
                    <div
                      className="tm-core-grid"
                      style={{
                        gridTemplateColumns: `repeat(${resolveCoreGridColumns(perf.cpu.perCoreUsagePct.length)}, minmax(0, 1fr))`,
                      }}
                    >
                      {perf.cpu.perCoreUsagePct.map((val, idx) => (
                        <div key={idx} className="tm-core-card">
                          <div className="tm-core-head">
                            <span>CPU {idx}</span>
                            <span className="tm-td-mono">{val.toFixed(0)}%</span>
                          </div>
                          <div className="tm-core-chart-wrap">
                            <SparklineChart
                              values={history.perCore[idx] || [val]}
                              fillContainer
                              showGrid={false}
                              colorVar="var(--tm-chart-cpu)"
                            />
                          </div>
                        </div>
                      ))}
                    </div>
                  )}

                  <div className="tm-perf-bottom">
                    <div className="tm-metrics-grid tm-metrics-grid--cols-3">
                      <div className="tm-metric-tile">
                        <div className="tm-metric-label">{t('taskManager.utilization')}</div>
                        <div className="tm-metric-val tm-metric-val--lg">{perf.cpu.usagePct.toFixed(1)}%</div>
                      </div>
                      <div className="tm-metric-tile">
                        <div className="tm-metric-label">{t('taskManager.speed')}</div>
                        <div className="tm-metric-val tm-metric-val--lg">
                          {(perf.cpu.currentMhz / 1000).toFixed(2)} GHz
                        </div>
                      </div>
                      <div className="tm-metric-tile">
                        <div className="tm-metric-label">{t('taskManager.processes', 'Processes')}</div>
                        <div className="tm-metric-val tm-metric-val--lg">{perf.cpu.processCount.toLocaleString()}</div>
                      </div>
                      <div className="tm-metric-tile">
                        <div className="tm-metric-label">{t('taskManager.threads', 'Threads')}</div>
                        <div className="tm-metric-val">{perf.cpu.threadCount.toLocaleString()}</div>
                      </div>
                      <div className="tm-metric-tile">
                        <div className="tm-metric-label">{t('taskManager.handles')}</div>
                        <div className="tm-metric-val">{perf.cpu.handleCount.toLocaleString()}</div>
                      </div>
                      <div className="tm-metric-tile">
                        <div className="tm-metric-label">{t('taskManager.uptime')}</div>
                        <div className="tm-metric-val">{formatUptime(perf.cpu.uptimeSeconds)}</div>
                      </div>
                    </div>
                    <div className="tm-spec-list">
                      <div className="tm-spec-row">
                        <span className="tm-spec-key">{t('taskManager.baseSpeed', 'Base speed')}</span>
                        <span className="tm-spec-val">{(perf.cpu.baseMhz / 1000).toFixed(2)} GHz</span>
                      </div>
                      <div className="tm-spec-row">
                        <span className="tm-spec-key">{t('taskManager.sockets', 'Sockets')}</span>
                        <span className="tm-spec-val">{perf.cpu.sockets ?? 1}</span>
                      </div>
                      <div className="tm-spec-row">
                        <span className="tm-spec-key">{t('taskManager.cores')}</span>
                        <span className="tm-spec-val">{perf.cpu.physicalCores}C / {perf.cpu.logicalCores}T</span>
                      </div>
                      <div className="tm-spec-row">
                        <span className="tm-spec-key">{t('taskManager.virtualization', 'Virtualization')}</span>
                        <span className="tm-spec-val">
                          {perf.cpu.virtualizationEnabled
                            ? t('taskManager.enabled', 'Enabled')
                            : t('taskManager.disabled', 'Disabled')}
                        </span>
                      </div>
                      {(perf.cpu.l1CacheBytes ?? 0) > 0 && (
                        <div className="tm-spec-row">
                          <span className="tm-spec-key">{t('taskManager.l1Cache', 'L1 cache')}</span>
                          <span className="tm-spec-val">{formatBytes(perf.cpu.l1CacheBytes ?? 0)}</span>
                        </div>
                      )}
                      {(perf.cpu.l2CacheBytes ?? 0) > 0 && (
                        <div className="tm-spec-row">
                          <span className="tm-spec-key">{t('taskManager.l2Cache', 'L2 cache')}</span>
                          <span className="tm-spec-val">{formatBytes(perf.cpu.l2CacheBytes ?? 0)}</span>
                        </div>
                      )}
                      {(perf.cpu.l3CacheBytes ?? 0) > 0 && (
                        <div className="tm-spec-row">
                          <span className="tm-spec-key">{t('taskManager.l3Cache', 'L3 cache')}</span>
                          <span className="tm-spec-val">{formatBytes(perf.cpu.l3CacheBytes ?? 0)}</span>
                        </div>
                      )}
                    </div>
                  </div>
                </>
              )}

              {perfCategory === 'memory' && perf && (
                <>
                  <div className="tm-perf-header">
                    <div>
                      <div className="tm-perf-title">{t('taskManager.memory')}</div>
                      <div className="tm-perf-subtitle">{formatBytes(perf.memory.totalBytes)}</div>
                    </div>
                    <span className="tm-perf-hero-val">{perf.memory.usagePct.toFixed(1)}%</span>
                  </div>

                  <div className="tm-chart-frame tm-chart-frame--fill">
                    <div className="tm-chart-axis-head">
                      <span>{t('taskManager.memInUse')}</span>
                      <span className="tm-td-mono">{formatBytes(perf.memory.totalBytes)}</span>
                    </div>
                    <div className="tm-chart-canvas-fill">
                      <SparklineChart values={history.memory} fillContainer colorVar="var(--tm-chart-mem)" />
                    </div>
                    <div className="tm-chart-axis-foot">
                      <span>60s</span>
                      <span>0</span>
                    </div>
                  </div>

                  <div className="tm-comp-bar-wrap">
                    <div className="tm-comp-bar">
                      <div
                        className="tm-comp-seg tm-comp-seg--primary"
                        style={{ width: `${Math.min(100, perf.memory.usagePct)}%` }}
                        title={`${t('taskManager.memInUse')}: ${formatBytes(perf.memory.usedBytes)}`}
                      />
                      <div
                        className="tm-comp-seg tm-comp-seg--cached"
                        style={{
                          width: `${Math.min(
                            Math.max(0, 100 - perf.memory.usagePct),
                            perf.memory.totalBytes > 0
                              ? (perf.memory.cachedBytes / perf.memory.totalBytes) * 100
                              : 0,
                          )}%`,
                        }}
                        title={`${t('taskManager.memCached')}: ${formatBytes(perf.memory.cachedBytes)}`}
                      />
                    </div>
                  </div>

                  <div className="tm-perf-bottom">
                    <div className="tm-metrics-grid tm-metrics-grid--cols-3">
                      <div className="tm-metric-tile">
                        <div className="tm-metric-label">{t('taskManager.memInUse')}</div>
                        <div className="tm-metric-val tm-metric-val--lg">{formatBytes(perf.memory.usedBytes)}</div>
                      </div>
                      <div className="tm-metric-tile">
                        <div className="tm-metric-label">{t('taskManager.memAvailable')}</div>
                        <div className="tm-metric-val tm-metric-val--lg">{formatBytes(perf.memory.availableBytes)}</div>
                      </div>
                      <div className="tm-metric-tile">
                        <div className="tm-metric-label">{t('taskManager.memCached')}</div>
                        <div className="tm-metric-val tm-metric-val--lg">{formatBytes(perf.memory.cachedBytes)}</div>
                      </div>
                      <div className="tm-metric-tile">
                        <div className="tm-metric-label">{t('taskManager.memCommitted')}</div>
                        <div className="tm-metric-val">
                          {formatBytes(perf.memory.committedBytes)} / {formatBytes(perf.memory.commitLimitBytes)}
                        </div>
                      </div>
                      <div className="tm-metric-tile">
                        <div className="tm-metric-label">{t('taskManager.memPagedPool')}</div>
                        <div className="tm-metric-val">{formatBytes(perf.memory.pagedPoolBytes)}</div>
                      </div>
                      <div className="tm-metric-tile">
                        <div className="tm-metric-label">{t('taskManager.memNonPagedPool')}</div>
                        <div className="tm-metric-val">{formatBytes(perf.memory.nonPagedPoolBytes)}</div>
                      </div>
                    </div>
                    <div className="tm-spec-list">
                      {(perf.memory.speedMTs ?? 0) > 0 && (
                        <div className="tm-spec-row">
                          <span className="tm-spec-key">{t('taskManager.memSpeed', 'Speed')}</span>
                          <span className="tm-spec-val">{perf.memory.speedMTs} MT/s</span>
                        </div>
                      )}
                      {(perf.memory.slotsTotal ?? 0) > 0 && (
                        <div className="tm-spec-row">
                          <span className="tm-spec-key">{t('taskManager.memSlotsUsed', 'Slots used')}</span>
                          <span className="tm-spec-val">
                            {perf.memory.slotsUsed ?? 0} / {perf.memory.slotsTotal}
                          </span>
                        </div>
                      )}
                      {perf.memory.formFactor && (
                        <div className="tm-spec-row">
                          <span className="tm-spec-key">{t('taskManager.memFormFactor', 'Form factor')}</span>
                          <span className="tm-spec-val">{perf.memory.formFactor}</span>
                        </div>
                      )}
                      {(perf.memory.hardwareReservedBytes ?? 0) > 0 && (
                        <div className="tm-spec-row">
                          <span className="tm-spec-key">{t('taskManager.memHardwareReserved', 'Hardware reserved')}</span>
                          <span className="tm-spec-val">{formatBytes(perf.memory.hardwareReservedBytes ?? 0)}</span>
                        </div>
                      )}
                    </div>
                  </div>
                </>
              )}

              {perfCategory === 'disk' && perf && (
                <>
                  <div className="tm-perf-header">
                    <div>
                      <div className="tm-perf-title">{t('taskManager.disk')}</div>
                      <div className="tm-perf-subtitle">
                        {perf.disk.disks[0]?.model || t('taskManager.diskThroughputHint')}
                      </div>
                    </div>
                    <span className="tm-perf-hero-val">{perf.disk.activeTimePct.toFixed(1)}%</span>
                  </div>

                  <div className="tm-chart-frame tm-chart-frame--fill">
                    <div className="tm-chart-axis-head">
                      <span className="tm-chart-legend">
                        <span className="tm-legend-dot tm-legend-dot--read" />
                        {t('taskManager.readSpeed')}
                        <span className="tm-legend-dot tm-legend-dot--write" />
                        {t('taskManager.writeSpeed')}
                      </span>
                      <span className="tm-td-mono">{formatRate(maxDiskRate)}</span>
                    </div>
                    <div className="tm-chart-canvas-fill">
                      <SparklineChart
                        values={history.diskRead}
                        secondaryValues={history.diskWrite}
                        maxValue={maxDiskRate}
                        fillContainer
                        colorVar="var(--tm-chart-disk-read)"
                        secondaryColorVar="var(--tm-chart-disk-write)"
                      />
                    </div>
                    <div className="tm-chart-axis-foot">
                      <span>60s</span>
                      <span>0</span>
                    </div>
                  </div>

                  <div className="tm-perf-bottom">
                    <div className="tm-metrics-grid">
                      <div className="tm-metric-tile">
                        <div className="tm-metric-label">{t('taskManager.activeTime')}</div>
                        <div className="tm-metric-val tm-metric-val--lg">{perf.disk.activeTimePct.toFixed(1)}%</div>
                      </div>
                      <div className="tm-metric-tile">
                        <div className="tm-metric-label">{t('taskManager.avgResponseTime', 'Average response time')}</div>
                        <div className="tm-metric-val tm-metric-val--lg">
                          {(perf.disk.avgResponseMs ?? 0).toFixed(1)} ms
                        </div>
                      </div>
                      <div className="tm-metric-tile">
                        <div className="tm-metric-label">{t('taskManager.readSpeed')}</div>
                        <div className="tm-metric-val">{formatRate(perf.disk.readBytesPerSec)}</div>
                      </div>
                      <div className="tm-metric-tile">
                        <div className="tm-metric-label">{t('taskManager.writeSpeed')}</div>
                        <div className="tm-metric-val">{formatRate(perf.disk.writeBytesPerSec)}</div>
                      </div>
                    </div>
                    <div className="tm-spec-list">
                      {perf.disk.disks.length === 1 ? (
                        (() => {
                          const d = perf.disk.disks[0];
                          return (
                            <>
                              <div className="tm-spec-row">
                                <span className="tm-spec-key">{t('taskManager.disk')}</span>
                                <span className="tm-spec-val" title={d.name}>{d.name}</span>
                              </div>
                              {(d.capacityBytes ?? 0) > 0 && (
                                <div className="tm-spec-row">
                                  <span className="tm-spec-key">{t('taskManager.diskCapacity', 'Capacity')}</span>
                                  <span className="tm-spec-val">{formatBytes(d.capacityBytes ?? 0)}</span>
                                </div>
                              )}
                              {d.mediaType && (
                                <div className="tm-spec-row">
                                  <span className="tm-spec-key">{t('taskManager.diskType', 'Type')}</span>
                                  <span className="tm-spec-val">{d.mediaType}</span>
                                </div>
                              )}
                              <div className="tm-spec-row">
                                <span className="tm-spec-key">{t('taskManager.systemDisk', 'System disk')}</span>
                                <span className="tm-spec-val">
                                  {d.isSystemDisk ? t('taskManager.yes', 'Yes') : t('taskManager.no', 'No')}
                                </span>
                              </div>
                              <div className="tm-spec-row">
                                <span className="tm-spec-key">{t('taskManager.pageFile', 'Page file')}</span>
                                <span className="tm-spec-val">
                                  {d.hasPageFile ? t('taskManager.yes', 'Yes') : t('taskManager.no', 'No')}
                                </span>
                              </div>
                            </>
                          );
                        })()
                      ) : (
                        perf.disk.disks.map((d) => (
                          <div key={d.index} className="tm-spec-disk-item" title={d.model || d.name}>
                            <div className="tm-spec-disk-head">
                              <span className="tm-spec-disk-name">
                                {d.name}
                                {d.mediaType ? ` · ${d.mediaType}` : ''}
                              </span>
                              <span>{d.activeTimePct.toFixed(0)}%</span>
                            </div>
                            <div className="tm-spec-disk-meta">
                              <span>
                                {(d.capacityBytes ?? 0) > 0 ? formatBytes(d.capacityBytes ?? 0) : (d.model || '')}
                              </span>
                              <span>
                                {formatRate(d.readBytesPerSec)} / {formatRate(d.writeBytesPerSec)}
                              </span>
                            </div>
                          </div>
                        ))
                      )}
                    </div>
                  </div>
                </>
              )}

              {perfCategory === 'network' && perf && (
                <>
                  <div className="tm-perf-header">
                    <div>
                      <div className="tm-perf-title">{t('taskManager.network')}</div>
                      <div className="tm-perf-subtitle">
                        {perf.network.adapters[0]?.description || t('taskManager.noActiveAdapter')}
                      </div>
                    </div>
                    <span className="tm-perf-hero-val">{formatRate(perf.network.recvBytesPerSec)}</span>
                  </div>

                  <div className="tm-chart-frame tm-chart-frame--fill">
                    <div className="tm-chart-axis-head">
                      <span className="tm-chart-legend">
                        <span className="tm-legend-dot tm-legend-dot--recv" />
                        {t('taskManager.receiveRate')}
                        <span className="tm-legend-dot tm-legend-dot--send" />
                        {t('taskManager.sendRate')}
                      </span>
                      <span className="tm-td-mono">{formatRate(maxNetRate)}</span>
                    </div>
                    <div className="tm-chart-canvas-fill">
                      <SparklineChart
                        values={history.netRecv}
                        secondaryValues={history.netSend}
                        maxValue={maxNetRate}
                        fillContainer
                        colorVar="var(--tm-chart-net-recv)"
                        secondaryColorVar="var(--tm-chart-net-send)"
                      />
                    </div>
                    <div className="tm-chart-axis-foot">
                      <span>60s</span>
                      <span>0</span>
                    </div>
                  </div>

                  <div className="tm-perf-bottom tm-perf-bottom--wide-spec">
                    <div className="tm-metrics-grid">
                      <div className="tm-metric-tile">
                        <div className="tm-metric-label">{t('taskManager.receiveRate')}</div>
                        <div className="tm-metric-val tm-metric-val--lg">{formatRate(perf.network.recvBytesPerSec)}</div>
                      </div>
                      <div className="tm-metric-tile">
                        <div className="tm-metric-label">{t('taskManager.sendRate')}</div>
                        <div className="tm-metric-val tm-metric-val--lg">{formatRate(perf.network.sendBytesPerSec)}</div>
                      </div>
                      <div className="tm-metric-tile">
                        <div className="tm-metric-label">{t('taskManager.linkSpeed', 'Link speed')}</div>
                        <div className="tm-metric-val">
                          {(perf.network.adapters[0]?.linkSpeedMbps ?? 0) > 0
                            ? `${perf.network.adapters[0].linkSpeedMbps} Mbps`
                            : '--'}
                        </div>
                      </div>
                      <div className="tm-metric-tile">
                        <div className="tm-metric-label">{t('taskManager.connectionType', 'Connection type')}</div>
                        <div className="tm-metric-val">
                          {perf.network.adapters[0]?.connectionType || '--'}
                        </div>
                      </div>
                    </div>
                    <div className="tm-spec-list">
                      {perf.network.adapters[0] && (
                        <>
                          <div className="tm-spec-row">
                            <span className="tm-spec-key">{t('taskManager.adapterName', 'Adapter name')}</span>
                            <span className="tm-spec-val" title={perf.network.adapters[0].name}>
                              {perf.network.adapters[0].name}
                            </span>
                          </div>
                          {perf.network.adapters[0].ipv4 && (
                            <div className="tm-spec-row">
                              <span className="tm-spec-key">IPv4</span>
                              <span className="tm-spec-val" title={perf.network.adapters[0].ipv4}>
                                {perf.network.adapters[0].ipv4}
                              </span>
                            </div>
                          )}
                          {perf.network.adapters[0].ipv6 && (
                            <div className="tm-spec-row">
                              <span className="tm-spec-key">IPv6</span>
                              <span className="tm-spec-val" title={perf.network.adapters[0].ipv6}>
                                {perf.network.adapters[0].ipv6}
                              </span>
                            </div>
                          )}
                          {perf.network.adapters[0].dnsSuffix && (
                            <div className="tm-spec-row">
                              <span className="tm-spec-key">{t('taskManager.dnsName', 'DNS name')}</span>
                              <span className="tm-spec-val" title={perf.network.adapters[0].dnsSuffix}>
                                {perf.network.adapters[0].dnsSuffix}
                              </span>
                            </div>
                          )}
                        </>
                      )}
                    </div>
                  </div>
                </>
              )}

              {perfCategory === 'gpu' && perf && (
                <>
                  <div className="tm-perf-header">
                    <div>
                      <div className="tm-perf-title">GPU</div>
                      <div className="tm-perf-subtitle">{perf.gpu.name || '--'}</div>
                    </div>
                    <span className="tm-perf-hero-val">
                      {perf.gpu.usageAvailable ? `${perf.gpu.usagePct.toFixed(1)}%` : '--'}
                      {perf.gpu.tempAvailable ? ` · ${perf.gpu.tempC}°C` : ''}
                    </span>
                  </div>

                  <div className="tm-chart-frame tm-chart-frame--fill">
                    <div className="tm-chart-axis-head">
                      <span>{t('taskManager.utilization')}</span>
                      <span className="tm-td-mono">100%</span>
                    </div>
                    <div className="tm-chart-canvas-fill">
                      <SparklineChart values={history.gpu} fillContainer colorVar="var(--tm-chart-gpu)" />
                    </div>
                    <div className="tm-chart-axis-foot">
                      <span>60s</span>
                      <span>0</span>
                    </div>
                  </div>

                  <div className="tm-vram-bars">
                    <div className="tm-vram-bar-item">
                      <div className="tm-sidebar-stat-head">
                        <span>{t('taskManager.dedicatedVram')}</span>
                        <span className="tm-td-mono">
                          {formatBytes(perf.gpu.dedicatedUsedBytes)} / {formatBytes(perf.gpu.dedicatedTotalBytes)}
                        </span>
                      </div>
                      <div className="tm-sidebar-bar">
                        <div
                          className="tm-sidebar-bar-fill tm-sidebar-bar-fill--gpu"
                          style={{
                            width: `${perf.gpu.dedicatedTotalBytes > 0
                              ? Math.min(100, (perf.gpu.dedicatedUsedBytes / perf.gpu.dedicatedTotalBytes) * 100)
                              : 0}%`,
                          }}
                        />
                      </div>
                    </div>
                    <div className="tm-vram-bar-item">
                      <div className="tm-sidebar-stat-head">
                        <span>{t('taskManager.sharedVram')}</span>
                        <span className="tm-td-mono">
                          {formatBytes(perf.gpu.sharedUsedBytes)} / {formatBytes(perf.gpu.sharedTotalBytes)}
                        </span>
                      </div>
                      <div className="tm-sidebar-bar">
                        <div
                          className="tm-sidebar-bar-fill tm-sidebar-bar-fill--mem"
                          style={{
                            width: `${perf.gpu.sharedTotalBytes > 0
                              ? Math.min(100, (perf.gpu.sharedUsedBytes / perf.gpu.sharedTotalBytes) * 100)
                              : 0}%`,
                          }}
                        />
                      </div>
                    </div>
                  </div>

                  <div className="tm-perf-bottom">
                    <div className="tm-metrics-grid">
                      <div className="tm-metric-tile">
                        <div className="tm-metric-label">{t('taskManager.utilization')}</div>
                        <div className="tm-metric-val tm-metric-val--lg">
                          {perf.gpu.usageAvailable ? `${perf.gpu.usagePct.toFixed(1)}%` : '--'}
                        </div>
                      </div>
                      {perf.gpu.tempAvailable && (
                        <div className="tm-metric-tile">
                          <div className="tm-metric-label">{t('taskManager.gpuTemp')}</div>
                          <div className="tm-metric-val tm-metric-val--lg">{perf.gpu.tempC} °C</div>
                        </div>
                      )}
                      {perf.gpu.powerAvailable && (
                        <div className="tm-metric-tile">
                          <div className="tm-metric-label">{t('taskManager.gpuPower')}</div>
                          <div className="tm-metric-val">{perf.gpu.powerWatts?.toFixed(1)} W</div>
                        </div>
                      )}
                      {perf.gpu.fanAvailable && (
                        <div className="tm-metric-tile">
                          <div className="tm-metric-label">{t('taskManager.gpuFan')}</div>
                          <div className="tm-metric-val">{perf.gpu.fanPct}%</div>
                        </div>
                      )}
                    </div>
                    <div className="tm-spec-list">
                      {perf.gpu.driverVersion && (
                        <div className="tm-spec-row">
                          <span className="tm-spec-key">{t('taskManager.driverVersion', 'Driver version')}</span>
                          <span className="tm-spec-val" title={perf.gpu.driverVersion}>
                            {perf.gpu.driverVersion}
                          </span>
                        </div>
                      )}
                      {perf.gpu.driverDate && (
                        <div className="tm-spec-row">
                          <span className="tm-spec-key">{t('taskManager.driverDate', 'Driver date')}</span>
                          <span className="tm-spec-val">{perf.gpu.driverDate}</span>
                        </div>
                      )}
                      {perf.gpu.directXVersion && (
                        <div className="tm-spec-row">
                          <span className="tm-spec-key">{t('taskManager.directXVersion', 'DirectX version')}</span>
                          <span className="tm-spec-val">{perf.gpu.directXVersion}</span>
                        </div>
                      )}
                      {perf.gpu.pciLocation && (
                        <div className="tm-spec-row">
                          <span className="tm-spec-key">{t('taskManager.physicalLocation', 'Physical location')}</span>
                          <span className="tm-spec-val" title={perf.gpu.pciLocation}>
                            {perf.gpu.pciLocation}
                          </span>
                        </div>
                      )}
                    </div>
                  </div>
                </>
              )}
            </div>
          </section>
        )}

        {/* ══ 3. 历史性能回溯视图 ══════════════════════════════════════════════ */}
        {activeTab === 'history' && <HistoryPanel />}

        {/* ══ 4. 连接与端口视图 ════════════════════════════════════════════════ */}
        {activeTab === 'connections' && (
          <>
            <section className="tm-toolbar">
              <div className="tm-toolbar-group">
                <div className="tm-search-box">
                  <Search size={15} />
                  <input
                    ref={searchInputRef}
                    className="tm-search-input"
                    value={connSearch}
                    onChange={(e) => setConnSearch(e.target.value)}
                    placeholder={t('taskManager.searchConnPlaceholder')}
                  />
                </div>
                <div className="tm-segmented">
                  {(['ALL', 'TCP', 'UDP'] as const).map((proto) => (
                    <button
                      key={proto}
                      type="button"
                      className={`tm-seg-btn ${connProtoFilter === proto ? 'tm-seg-btn--active' : ''}`}
                      onClick={() => setConnProtoFilter(proto)}
                    >
                      {proto === 'ALL' ? t('taskManager.filterAll') : proto}
                    </button>
                  ))}
                </div>
              </div>
              <div className="tm-toolbar-group">
                <button
                  type="button"
                  className="tm-action-btn"
                  disabled={loadingConns}
                  onClick={() => void fetchConnections()}
                >
                  <RefreshCw size={14} />
                  {t('taskManager.refresh')}
                </button>
              </div>
            </section>

            <section className="tm-table-panel">
              <div ref={connScrollRef} className="tm-table-scroll">
                <table className="tm-table">
                  <colgroup>
                    <col style={{ width: '9%' }} />
                    <col style={{ width: '21%' }} />
                    <col style={{ width: '21%' }} />
                    <col style={{ width: '13%' }} />
                    <col style={{ width: '18%' }} />
                    <col style={{ width: '8%' }} />
                    <col style={{ width: '10%' }} />
                  </colgroup>
                  <thead>
                    <tr>
                      <th>{t('taskManager.colProtocol')}</th>
                      <th>{t('taskManager.colLocalAddr')}</th>
                      <th>{t('taskManager.colRemoteAddr')}</th>
                      <th>{t('taskManager.colState')}</th>
                      <th>{t('taskManager.colProcess')}</th>
                      <th>PID</th>
                      <th>{t('taskManager.colActions')}</th>
                    </tr>
                  </thead>
                  <tbody>
                    {connVirtual.topSpacerPx > 0 && (
                      <tr className="tm-virtual-spacer" aria-hidden="true">
                        <td colSpan={7} style={{ height: `${connVirtual.topSpacerPx}px`, padding: 0, border: 'none' }} />
                      </tr>
                    )}
                    {visibleConnections.map((conn, idx) => (
                      <tr key={`${conn.protocol}-${conn.localAddr}-${conn.localPort}-${conn.remoteAddr}-${conn.remotePort}-${conn.pid}-${idx}`}>
                        <td className="tm-td-mono">{conn.protocol}</td>
                        <td className="tm-td-mono">{conn.localAddr}:{conn.localPort}</td>
                        <td className="tm-td-mono">
                          {conn.remotePort > 0 ? `${conn.remoteAddr}:${conn.remotePort}` : conn.remoteAddr}
                        </td>
                        <td className="tm-td-mono">{conn.state}</td>
                        <td>
                          <button
                            type="button"
                            className="tm-seg-btn"
                            onClick={() => {
                              setSearchQuery(String(conn.pid));
                              setActiveTab('processes');
                            }}
                            title={t('taskManager.jumpToProcess')}
                          >
                            {conn.processName}
                          </button>
                        </td>
                        <td className="tm-td-mono">{conn.pid}</td>
                        <td>
                          {conn.protocol === 'TCP' && conn.state === 'ESTABLISHED' && (
                            <button
                              type="button"
                              className="tm-action-btn tm-action-btn--danger"
                              style={{ height: '26px', padding: '0 8px' }}
                              onClick={() => void handleCloseTcp(conn)}
                              title={t('taskManager.disconnectTcp')}
                            >
                              <Unlink size={13} />
                            </button>
                          )}
                        </td>
                      </tr>
                    ))}
                    {connVirtual.bottomSpacerPx > 0 && (
                      <tr className="tm-virtual-spacer" aria-hidden="true">
                        <td colSpan={7} style={{ height: `${connVirtual.bottomSpacerPx}px`, padding: 0, border: 'none' }} />
                      </tr>
                    )}
                  </tbody>
                </table>
              </div>
            </section>
          </>
        )}

        {/* ══ 5. Windows 服务视图 ══════════════════════════════════════════════ */}
        {activeTab === 'services' && <ServicesPanel />}

        {/* ══ 6. 开机启动项视图 ════════════════════════════════════════════════ */}
        {activeTab === 'startup' && <StartupPanel />}

        {/* ══ 7. 文件占用解锁视图（联动 FileLocksmith）═══════════════════════════ */}
        {activeTab === 'locks' && (
          <>
            <section className="tm-locks-bar">
              <div className="tm-search-box" style={{ flex: 1, minWidth: '300px' }}>
                <LockOpen size={15} />
                <input
                  ref={searchInputRef}
                  className="tm-search-input"
                  value={lockPath}
                  onChange={(e) => setLockPath(e.target.value)}
                  onKeyDown={(e) => {
                    if (e.key === 'Enter') void handleScanLocks();
                  }}
                  placeholder={t('taskManager.lockPathPlaceholder')}
                />
              </div>
              <button
                type="button"
                className="tm-action-btn"
                onClick={() => void handleBrowseLockTarget(false)}
              >
                <FileIcon size={14} />
                {t('taskManager.pickFile')}
              </button>
              <button
                type="button"
                className="tm-action-btn"
                onClick={() => void handleBrowseLockTarget(true)}
              >
                <FolderOpen size={14} />
                {t('taskManager.pickFolder')}
              </button>
              <button
                type="button"
                className="tm-action-btn tm-action-btn--primary"
                disabled={scanningLocks || !lockPath.trim()}
                onClick={() => void handleScanLocks()}
              >
                <Search size={14} />
                {scanningLocks ? t('taskManager.scanning') : t('taskManager.scanLocks')}
              </button>
            </section>

            <section className="tm-table-panel">
              {!lockScan ? (
                <div className="tm-empty-state">
                  <LockOpen size={30} />
                  <div>{t('taskManager.lockEmptyHint')}</div>
                </div>
              ) : lockScan.processes.length === 0 ? (
                <div className="tm-empty-state">
                  <Shield size={30} />
                  <div>{t('taskManager.noLocksFound')}</div>
                  <CodeBadge>{lockScan.targetPath}</CodeBadge>
                </div>
              ) : (
                <div className="tm-table-scroll">
                  <table className="tm-table">
                    <colgroup>
                      <col style={{ width: '26%' }} />
                      <col style={{ width: '10%' }} />
                      <col style={{ width: '44%' }} />
                      <col style={{ width: '20%' }} />
                    </colgroup>
                    <thead>
                      <tr>
                        <th>{t('taskManager.colProcess')}</th>
                        <th>PID</th>
                        <th>{t('taskManager.colPath')}</th>
                        <th>{t('taskManager.colActions')}</th>
                      </tr>
                    </thead>
                    <tbody>
                      {lockScan.processes.map((proc) => (
                        <tr key={proc.pid}>
                          <td>
                            <div className="tm-proc-name-cell">
                              <span className="tm-proc-title">{proc.displayName || proc.exeName}</span>
                              {proc.risk === 'critical' && (
                                <span className="tm-risk-badge"><Shield size={12} /></span>
                              )}
                            </div>
                          </td>
                          <td className="tm-td-mono">{proc.pid}</td>
                          <td className="tm-td-mono" title={proc.exePath}>
                            {proc.exePath || proc.exeName}
                          </td>
                          <td>
                            {proc.risk === 'explorer' ? (
                              <button
                                type="button"
                                className="tm-action-btn"
                                onClick={() => void handleRestartExplorer()}
                              >
                                <RefreshCw size={13} />
                                {t('taskManager.restartExplorer')}
                              </button>
                            ) : (
                              <button
                                type="button"
                                className="tm-action-btn tm-action-btn--danger"
                                disabled={proc.risk === 'critical'}
                                onClick={async () => {
                                  await handleTerminate([proc.pid], false);
                                  void handleScanLocks();
                                }}
                              >
                                <Trash2 size={13} />
                                {t('taskManager.endTask')}
                              </button>
                            )}
                          </td>
                        </tr>
                      ))}
                    </tbody>
                  </table>
                </div>
              )}
            </section>
          </>
        )}
      </main>
      </div>

      {/* ── 右键上下文菜单 ── */}
      {contextMenu && (
        <div
          className="tm-context-menu"
          style={{ left: `${contextMenu.x}px`, top: `${contextMenu.y}px` }}
          onClick={(e) => e.stopPropagation()}
        >
          <button
            type="button"
            className="tm-ctx-item tm-ctx-item--danger"
            onClick={() => {
              const pid = contextMenu.process.pid;
              setContextMenu(null);
              void handleTerminate([pid], false);
            }}
          >
            <span>{t('taskManager.endTask')}</span>
            <Trash2 size={14} />
          </button>
          <button
            type="button"
            className="tm-ctx-item tm-ctx-item--danger"
            onClick={() => {
              const pid = contextMenu.process.pid;
              setContextMenu(null);
              void handleTerminate([pid], true);
            }}
          >
            <span>{t('taskManager.endProcessTree')}</span>
            <GitBranch size={14} />
          </button>
          <div className="tm-ctx-sep" />
          <button
            type="button"
            className="tm-ctx-item"
            onClick={() => {
              const p = contextMenu.process;
              setContextMenu(null);
              void handleToggleEcoMode(p.pid, !p.efficiencyMode);
            }}
          >
            <span>
              {contextMenu.process.efficiencyMode
                ? t('taskManager.disableEcoMode')
                : t('taskManager.enableEcoMode')}
            </span>
            <Leaf size={14} />
          </button>
          <div className="tm-ctx-sep" />
          <div className="tm-ctx-label">{t('taskManager.setPriority')}</div>
          {(['high', 'above_normal', 'normal', 'below_normal', 'idle'] as ProcessPriority[]).map((prio) => (
            <button
              key={prio}
              type="button"
              className="tm-ctx-item"
              onClick={() => {
                const pid = contextMenu.process.pid;
                setContextMenu(null);
                void handleSetPriority(pid, prio);
              }}
            >
              <span>{t(`taskManager.priority.${prio}` as never)}</span>
              {contextMenu.process.priority === prio && <Activity size={13} />}
            </button>
          ))}
          <div className="tm-ctx-sep" />
          <button
            type="button"
            className="tm-ctx-item"
            onClick={() => {
              const pid = contextMenu.process.pid;
              setContextMenu(null);
              void handleOpenLocation(pid);
            }}
          >
            <span>{t('taskManager.openFileLocation')}</span>
            <FolderOpen size={14} />
          </button>
          {contextMenu.process.exePath && (
            <button
              type="button"
              className="tm-ctx-item"
              onClick={() => {
                const p = contextMenu.process.exePath;
                setContextMenu(null);
                handleCopyPath(p);
              }}
            >
              <span>{t('taskManager.copyPath')}</span>
              <Copy size={14} />
            </button>
          )}
        </div>
      )}

      {/* ── 运行新任务弹窗 ── */}
      <RunTaskModal open={runTaskOpen} onClose={() => setRunTaskOpen(false)} />

      {/* ── 底部状态栏 ── */}
      <footer className="tm-statusbar">
        <div className="tm-status-items">
          <span>{t('taskManager.statusProcesses', { count: snapshot?.processes.length ?? 0 })}</span>
          <span>
            {t('taskManager.threads')}: {perf?.cpu.threadCount ?? 0}
          </span>
          <span>
            {t('taskManager.uptime')}: {perf ? formatUptime(perf.cpu.uptimeSeconds) : '--'}
          </span>
        </div>
        <span>{t('taskManager.holdCtrlHint')}</span>
      </footer>
    </div>
  );
};

export default TaskManagerApp;
