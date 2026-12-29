/* ─────────────────────────────────────────────────────────────────────────────
 * AppUninstallerApp.tsx — FuyuKit 独立 Apple 液态玻璃软件卸载器 (类似 Geek)
 *
 * 核心能力:
 *   1. 双源枚举: Win32 桌面应用 + Microsoft Store (UWP/MSIX) 应用，秒开列表 + 异步体积与图标补全。
 *   2. 常用操作: 普通卸载、静默卸载、强制移除 (跳过原厂卸载器直接扫描残留)、打开安装目录、
 *      跳转注册表、在线搜索、复制信息、移除无效条目、导出 HTML/CSV 报告。
 *   3. 安全残留清理: 置信度分级 (仅高置信默认勾选)、文件默认移入回收站、注册表删除前自动导出
 *      UTF-16LE .reg 备份。
 *   4. 占用联动解锁: 清理遇占用直接展示占用进程，支持安全解锁、重启资源管理器与重启后删除。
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
  AlertTriangle,
  Archive,
  ArrowDown,
  ArrowUp,
  Copy,
  Database,
  Download,
  ExternalLink,
  Filter,
  FolderOpen,
  Globe,
  HardDrive,
  LockOpen,
  Minus,
  Package,
  Radar,
  RefreshCw,
  ScrollText,
  Search,
  Shield,
  Square,
  Trash2,
  X,
  Zap,
} from 'lucide-react';
import { useTranslation } from 'react-i18next';
import { toast } from 'sonner';
import { AppToaster } from './components/AppToaster';
import { WindowResizeHandles } from './components/WindowResizeHandles';
import { readStoredTheme, useAppearance, type Theme } from './hooks/useAppearance';
import { bridgeRequest, useBridgeEvent } from './hooks/useBridge';
import {
  compareApps,
  filterApps,
  formatBytes,
  getFullRegistryDisplayPath,
  groupLeftovers,
  type AppSortField,
  type AppSourceFilter,
  type AppUninstallerConfig,
  type CleanupResult,
  type InstalledAppItem,
  type InstallMonitorState,
  type InstallTraceSummary,
  type LeftoverItem,
  type LeftoverScanResult,
  type UninstallRunResult,
} from './uninstaller/types';
import './components/TitleBar.css';
import './components/UIKit.css';
import './App.css';
import './AppUninstallerApp.css';

interface ContextMenuState {
  x: number;
  y: number;
  app: InstalledAppItem;
}

interface ConfirmDialogState {
  mode: 'uninstall' | 'quiet' | 'force' | 'removeEntry';
  app: InstalledAppItem;
}

const DEFAULT_CONFIG: AppUninstallerConfig = {
  enabled: true,
  hotkey: '',
  useRecycleBin: true,
  createRegBackup: true,
  showSystemComponents: false,
  showUpdates: false,
};

const ICON_BATCH_SIZE = 32;

const DEFAULT_MONITOR_STATE: InstallMonitorState = {
  status: 'idle',
  installerPath: '',
  installerName: '',
  elapsedMs: 0,
  rawEventCount: 0,
  watchCount: 0,
  overflowed: false,
  hasSavedTrace: false,
  savedTrace: null,
  error: '',
};

export const AppUninstallerApp: FC = () => {
  const { t } = useTranslation();
  const [theme, setTheme] = useState<Theme>(() => (readStoredTheme() === 'light' ? 'light' : 'dark'));
  useAppearance((payload) => {
    if (payload.theme === 'light' || payload.theme === 'dark') {
      setTheme(payload.theme);
    }
  });

  const [isMaximized, setIsMaximized] = useState(false);
  const [isElevated, setIsElevated] = useState(false);
  const [config, setConfig] = useState<AppUninstallerConfig>(DEFAULT_CONFIG);

  const [apps, setApps] = useState<InstalledAppItem[]>([]);
  const [loading, setLoading] = useState(true);
  const [elapsedMs, setElapsedMs] = useState(0);
  const [sourceFilter, setSourceFilter] = useState<AppSourceFilter>('all');
  const [searchQuery, setSearchQuery] = useState('');
  const [sortField, setSortField] = useState<AppSortField>('name');
  const [sortDesc, setSortDesc] = useState(false);
  const [selectedId, setSelectedId] = useState<string>('');
  const [showFilters, setShowFilters] = useState(false);
  const [showExportMenu, setShowExportMenu] = useState(false);

  const [icons, setIcons] = useState<Record<string, string>>({});
  const iconCacheRef = useRef<Set<string>>(new Set());
  const sizeRequestedRef = useRef<Set<string>>(new Set());
  const searchInputRef = useRef<HTMLInputElement | null>(null);

  const [contextMenu, setContextMenu] = useState<ContextMenuState | null>(null);
  const [confirmState, setConfirmState] = useState<ConfirmDialogState | null>(null);
  const [busyMessage, setBusyMessage] = useState<string>('');

  // Leftover review state
  const [scanResult, setScanResult] = useState<LeftoverScanResult | null>(null);
  const [checkedIds, setCheckedIds] = useState<Set<string>>(new Set());
  const [useRecycleBin, setUseRecycleBin] = useState(true);
  const [createRegBackup, setCreateRegBackup] = useState(true);
  const [cleanupResult, setCleanupResult] = useState<CleanupResult | null>(null);
  const [scanningLeftovers, setScanningLeftovers] = useState(false);
  const [cleaningLeftovers, setCleaningLeftovers] = useState(false);

  // Install Monitor state
  const [monitorState, setMonitorState] = useState<InstallMonitorState>(DEFAULT_MONITOR_STATE);
  const [traces, setTraces] = useState<InstallTraceSummary[]>([]);
  const [showTracesModal, setShowTracesModal] = useState(false);
  const lastSavedTraceIdRef = useRef<string>('');

  useBridgeEvent('appUninstaller:maximizedChanged', (raw: unknown) => {
    if (raw && typeof raw === 'object') {
      const m = (raw as { isMaximized?: boolean }).isMaximized;
      if (typeof m === 'boolean') setIsMaximized(m);
    }
  });

  useBridgeEvent('appUninstaller:configChanged', (raw: unknown) => {
    if (raw && typeof raw === 'object') {
      const partial = raw as Partial<AppUninstallerConfig>;
      setConfig((prev) => ({ ...prev, ...partial }));
      if (typeof partial.useRecycleBin === 'boolean') setUseRecycleBin(partial.useRecycleBin);
      if (typeof partial.createRegBackup === 'boolean') setCreateRegBackup(partial.createRegBackup);
    }
  });

  const loadTraces = useCallback(async () => {
    const res = await bridgeRequest<{ traces?: InstallTraceSummary[] }>(
      'appUninstaller.listTraces',
      undefined,
      { silent: true },
    );
    if (Array.isArray(res?.traces)) setTraces(res.traces);
  }, []);

  const loadIconsForApps = useCallback(async (list: InstalledAppItem[]) => {
    const pending = list
      .map((a) => a.id)
      .filter((id) => !iconCacheRef.current.has(id));
    if (pending.length === 0) return;

    for (let i = 0; i < pending.length; i += ICON_BATCH_SIZE) {
      const batch = pending.slice(i, i + ICON_BATCH_SIZE);
      for (const id of batch) iconCacheRef.current.add(id);
      const res = await bridgeRequest<{ success?: boolean; icons?: Record<string, string> }>(
        'appUninstaller.batchGetIcons',
        { ids: batch },
        { silent: true },
      );
      if (res?.success && res.icons && Object.keys(res.icons).length > 0) {
        setIcons((prev) => ({ ...prev, ...res.icons }));
      }
    }
  }, []);

  const loadMissingSizes = useCallback(async (list: InstalledAppItem[]) => {
    const ids = list
      .filter(
        (a) =>
          a.estimatedSizeBytes <= 0 &&
          Boolean(a.installLocation || a.packageFamilyName || a.uninstallString || a.displayIcon) &&
          !sizeRequestedRef.current.has(a.id),
      )
      .map((a) => a.id);
    if (ids.length === 0) return;
    for (const id of ids) sizeRequestedRef.current.add(id);

    const chunkSize = 12;
    for (let i = 0; i < ids.length; i += chunkSize) {
      const chunk = ids.slice(i, i + chunkSize);
      const res = await bridgeRequest<{ sizes?: Record<string, number> }>(
        'appUninstaller.computeSizes',
        { ids: chunk },
        { silent: true },
      );
      const map = res?.sizes;
      if (map && Object.keys(map).length > 0) {
        setApps((prev) =>
          prev.map((item) => {
            const computed = map[item.id];
            if (typeof computed === 'number' && computed > 0) {
              return { ...item, estimatedSizeBytes: computed, sizeComputed: true };
            }
            return item;
          }),
        );
      }
    }
  }, []);

  const loadApps = useCallback(
    async (opts?: { includeSystemComponents?: boolean; includeUpdates?: boolean }) => {
      setLoading(true);
      const incSys = opts?.includeSystemComponents ?? config.showSystemComponents;
      const incUpd = opts?.includeUpdates ?? config.showUpdates;
      try {
        const res = await bridgeRequest<{
          apps?: InstalledAppItem[];
          isElevated?: boolean;
          elapsedMs?: number;
        }>(
          'appUninstaller.listApps',
          { includeSystemComponents: incSys, includeUpdates: incUpd },
          { silent: true },
        );
        const list = Array.isArray(res?.apps) ? res.apps : [];
        setApps(list);
        setIsElevated(Boolean(res?.isElevated));
        setElapsedMs(Number(res?.elapsedMs || 0));
        void loadIconsForApps(list);
        void loadMissingSizes(list);
      } catch {
        toast.error(t('appUninstaller.toastLoadFailed'));
      } finally {
        setLoading(false);
      }
    },
    [config.showSystemComponents, config.showUpdates, loadIconsForApps, loadMissingSizes, t],
  );

  useEffect(() => {
    void (async () => {
      const [winState, cfg, monState, traceRes] = await Promise.all([
        bridgeRequest<{ isMaximized?: boolean }>('appUninstaller.getWindowState', undefined, { silent: true }),
        bridgeRequest<AppUninstallerConfig>('appUninstaller.getConfig', undefined, { silent: true }),
        bridgeRequest<InstallMonitorState>('appUninstaller.getMonitorState', undefined, { silent: true }),
        bridgeRequest<{ traces?: InstallTraceSummary[] }>('appUninstaller.listTraces', undefined, { silent: true }),
      ]);
      if (typeof winState?.isMaximized === 'boolean') setIsMaximized(winState.isMaximized);
      if (monState && typeof monState.status === 'string') setMonitorState(monState);
      if (Array.isArray(traceRes?.traces)) setTraces(traceRes.traces);
      const resolved = cfg && typeof cfg.enabled === 'boolean' ? cfg : DEFAULT_CONFIG;
      setConfig(resolved);
      setUseRecycleBin(resolved.useRecycleBin);
      setCreateRegBackup(resolved.createRegBackup);
      await loadApps({
        includeSystemComponents: resolved.showSystemComponents,
        includeUpdates: resolved.showUpdates,
      });
    })();
    // eslint-disable-next-line react-hooks/exhaustive-deps
  }, []);

  useBridgeEvent('appUninstaller:monitorChanged', (raw: unknown) => {
    if (!raw || typeof raw !== 'object') return;
    const next = raw as InstallMonitorState;
    setMonitorState(next);
    if (next.status === 'saved' && next.hasSavedTrace && next.savedTrace) {
      const marker = `${next.savedTrace.traceId}:${next.savedTrace.createdAt}`;
      if (lastSavedTraceIdRef.current !== marker) {
        lastSavedTraceIdRef.current = marker;
        toast.success(
          t('appUninstaller.toastTraceSaved', {
            name: next.savedTrace.appName || next.installerName,
            count: next.savedTrace.itemCount,
          }),
        );
        void loadApps();
        void loadTraces();
      }
    } else if (next.status === 'error' && next.error) {
      toast.error(next.error);
    }
  });

  // Global keyboard shortcuts inside uninstaller window
  useEffect(() => {
    const onKeyDown = (e: KeyboardEvent) => {
      if ((e.ctrlKey || e.metaKey) && e.key.toLowerCase() === 'f') {
        e.preventDefault();
        searchInputRef.current?.focus();
        searchInputRef.current?.select();
      } else if (e.key === 'Escape') {
        if (contextMenu) {
          setContextMenu(null);
        } else if (showExportMenu) {
          setShowExportMenu(false);
        } else if (showFilters) {
          setShowFilters(false);
        } else if (confirmState) {
          setConfirmState(null);
        } else if (scanResult && !cleaningLeftovers) {
          setScanResult(null);
          setCleanupResult(null);
        } else if (searchQuery) {
          setSearchQuery('');
        }
      } else if (e.key === 'F5') {
        e.preventDefault();
        void loadApps();
      }
    };
    window.addEventListener('keydown', onKeyDown);
    return () => window.removeEventListener('keydown', onKeyDown);
  }, [cleaningLeftovers, confirmState, contextMenu, loadApps, scanResult, searchQuery, showExportMenu, showFilters]);

  useEffect(() => {
    if (!contextMenu && !showExportMenu && !showFilters) return;
    const closeMenus = () => {
      setContextMenu(null);
      setShowExportMenu(false);
      setShowFilters(false);
    };
    window.addEventListener('click', closeMenus);
    return () => window.removeEventListener('click', closeMenus);
  }, [contextMenu, showExportMenu, showFilters]);

  const displayedApps = useMemo(() => {
    const filtered = filterApps(apps, sourceFilter, searchQuery);
    return [...filtered].sort((a, b) => compareApps(a, b, sortField, sortDesc));
  }, [apps, searchQuery, sortDesc, sortField, sourceFilter]);

  const selectedApp = useMemo(
    () => apps.find((a) => a.id === selectedId) ?? null,
    [apps, selectedId],
  );

  const totalSizeBytes = useMemo(
    () => displayedApps.reduce((sum, a) => sum + (a.estimatedSizeBytes || 0), 0),
    [displayedApps],
  );

  const leftoverGroups = useMemo(
    () => (scanResult ? groupLeftovers(scanResult.items) : []),
    [scanResult],
  );

  const handleSort = (field: AppSortField) => {
    if (sortField === field) setSortDesc((prev) => !prev);
    else {
      setSortField(field);
      setSortDesc(field === 'size' || field === 'installDate');
    }
  };

  const toggleConfigFlag = async (key: 'showSystemComponents' | 'showUpdates') => {
    const nextVal = !config[key];
    const nextCfg = { ...config, [key]: nextVal };
    setConfig(nextCfg);
    await bridgeRequest('appUninstaller.updateConfig', { [key]: nextVal }, { silent: true });
    await loadApps({
      includeSystemComponents: nextCfg.showSystemComponents,
      includeUpdates: nextCfg.showUpdates,
    });
  };

  const startLeftoverScan = useCallback(
    async (app: InstalledAppItem) => {
      setScanningLeftovers(true);
      setCleanupResult(null);
      setBusyMessage(t('appUninstaller.scanningLeftovers', { name: app.name }));
      try {
        const res = await bridgeRequest<LeftoverScanResult>(
          'appUninstaller.scanLeftovers',
          { id: app.id },
          { silent: true },
        );
        if (res && Array.isArray(res.items)) {
          setScanResult(res);
          const defaults = new Set(res.items.filter((i) => i.defaultSelected).map((i) => i.id));
          setCheckedIds(defaults);
          if (res.items.length === 0) {
            toast.success(t('appUninstaller.toastNoLeftovers', { name: app.name }));
          }
        }
      } catch {
        toast.error(t('appUninstaller.toastActionFailed'));
      } finally {
        setScanningLeftovers(false);
        setBusyMessage('');
      }
    },
    [t],
  );

  const executeConfirmedAction = async () => {
    if (!confirmState) return;
    const { mode, app } = confirmState;
    setConfirmState(null);

    if (mode === 'force') {
      await startLeftoverScan(app);
      return;
    }

    if (mode === 'removeEntry') {
      setBusyMessage(t('appUninstaller.removingEntry', { name: app.name }));
      try {
        const res = await bridgeRequest<{ success?: boolean; backupRegPath?: string; error?: string }>(
          'appUninstaller.removeEntry',
          { id: app.id },
          { silent: true },
        );
        if (res?.success) {
          toast.success(t('appUninstaller.toastEntryRemoved'));
          await loadApps();
        } else {
          toast.error(res?.error || t('appUninstaller.toastActionFailed'));
        }
      } finally {
        setBusyMessage('');
      }
      return;
    }

    const quiet = mode === 'quiet';
    setBusyMessage(t('appUninstaller.uninstallingApp', { name: app.name }));
    try {
      const res = await bridgeRequest<UninstallRunResult>(
        'appUninstaller.runUninstall',
        { id: app.id, quiet },
        { silent: true },
      );
      if (res?.cancelled) {
        toast.info(t('appUninstaller.toastCancelled'));
        return;
      }
      if (res?.timedOut) {
        toast.warning(t('appUninstaller.toastTimedOut'));
        await startLeftoverScan(app);
        return;
      }
      if (res?.error && !res?.success) {
        toast.error(res.error);
      } else {
        toast.success(t('appUninstaller.toastUninstalled', { name: app.name }));
      }
      await loadApps();
      if (app.source === 'win32') {
        await startLeftoverScan(app);
      }
    } finally {
      setBusyMessage('');
    }
  };

  const executeCleanup = async () => {
    if (!scanResult) return;
    const selectedItems: LeftoverItem[] = scanResult.items.filter((i) => checkedIds.has(i.id));
    if (selectedItems.length === 0) return;

    setCleaningLeftovers(true);
    try {
      const res = await bridgeRequest<CleanupResult>(
        'appUninstaller.cleanupLeftovers',
        { items: selectedItems, useRecycleBin, createRegBackup },
        { silent: true },
      );
      if (res) {
        setCleanupResult(res);
        if (res.deletedCount > 0) {
          toast.success(
            t('appUninstaller.toastCleaned', {
              count: res.deletedCount,
              size: formatBytes(res.freedBytes),
            }),
          );
        }
        if (res.lockedCount > 0) {
          toast.warning(t('appUninstaller.toastLockedFound', { count: res.lockedCount }));
        }
        await loadApps();
      }
    } finally {
      setCleaningLeftovers(false);
    }
  };

  const handleTerminateLock = async (pid: number) => {
    const res = await bridgeRequest<{ success?: boolean; error?: string }>(
      'appUninstaller.terminateLockProcess',
      { pid },
      { silent: true },
    );
    if (res?.success) toast.success(t('appUninstaller.toastProcessTerminated'));
    else toast.error(res?.error || t('appUninstaller.toastActionFailed'));
  };

  const handleRestartExplorer = async () => {
    const res = await bridgeRequest<{ success?: boolean; error?: string }>(
      'appUninstaller.restartExplorer',
      undefined,
      { silent: true },
    );
    if (res?.success) toast.success(t('appUninstaller.toastExplorerRestarted'));
    else toast.error(res?.error || t('appUninstaller.toastActionFailed'));
  };

  const handleScheduleRebootDelete = async (path: string) => {
    const res = await bridgeRequest<{ success?: boolean; error?: string }>(
      'appUninstaller.scheduleRebootDelete',
      { path },
      { silent: true },
    );
    if (res?.success) toast.success(t('appUninstaller.toastRebootScheduled'));
    else toast.error(res?.error || t('appUninstaller.toastActionFailed'));
  };

  const handleOpenFolder = async (app: InstalledAppItem) => {
    const res = await bridgeRequest<{ success?: boolean; error?: string }>(
      'appUninstaller.openFolder',
      { path: app.installLocation },
      { silent: true },
    );
    if (!res?.success) toast.error(res?.error || t('appUninstaller.toastActionFailed'));
  };

  const handleOpenReg = async (app: InstalledAppItem) => {
    const keyPath = getFullRegistryDisplayPath(app);
    if (!keyPath) return;
    const res = await bridgeRequest<{ success?: boolean; error?: string }>(
      'appUninstaller.openRegistryKey',
      { keyPath },
      { silent: true },
    );
    if (!res?.success) toast.error(res?.error || t('appUninstaller.toastActionFailed'));
  };

  const handleSearchOnline = async (app: InstalledAppItem) => {
    await bridgeRequest(
      'appUninstaller.searchOnline',
      { name: app.name, publisher: app.publisher },
      { silent: true },
    );
  };

  const handleCopyText = async (text: string) => {
    try {
      await navigator.clipboard.writeText(text);
      toast.success(t('appUninstaller.toastCopied'));
    } catch {
      toast.error(t('appUninstaller.toastActionFailed'));
    }
  };

  const handleExport = async (format: 'html' | 'csv') => {
    setShowExportMenu(false);
    const res = await bridgeRequest<{ success?: boolean; filePath?: string; error?: string }>(
      'appUninstaller.exportReport',
      {
        format,
        includeSystemComponents: config.showSystemComponents,
        includeUpdates: config.showUpdates,
      },
      { silent: true },
    );
    if (res?.success) {
      toast.success(t('appUninstaller.toastExported', { path: res.filePath || '' }));
    } else {
      toast.error(res?.error || t('appUninstaller.toastActionFailed'));
    }
  };

  const handleOpenBackups = async () => {
    await bridgeRequest('appUninstaller.openBackupFolder', undefined, { silent: true });
  };

  const handleStartInstallMonitor = async () => {
    setShowExportMenu(false);
    setShowFilters(false);
    const res = await bridgeRequest<{
      started?: boolean;
      cancelled?: boolean;
      error?: string;
      state?: InstallMonitorState;
    }>('appUninstaller.pickInstallerAndMonitor', undefined, { silent: true });
    if (res?.state) setMonitorState(res.state);
    if (!res?.started && !res?.cancelled && res?.error) {
      toast.error(res.error);
    }
  };

  const handleFinishMonitor = async () => {
    const res = await bridgeRequest<InstallMonitorState>(
      'appUninstaller.finishInstallMonitor',
      undefined,
      { silent: true },
    );
    if (res && typeof res.status === 'string') setMonitorState(res);
  };

  const handleCancelMonitor = async () => {
    const res = await bridgeRequest<InstallMonitorState>(
      'appUninstaller.cancelInstallMonitor',
      undefined,
      { silent: true },
    );
    if (res && typeof res.status === 'string') setMonitorState(res);
    toast.info(t('appUninstaller.toastTraceCancelled'));
  };

  const handleDeleteTrace = async (traceId: string) => {
    const res = await bridgeRequest<{ success?: boolean; error?: string }>(
      'appUninstaller.deleteTrace',
      { traceId },
      { silent: true },
    );
    if (res?.success) {
      toast.success(t('appUninstaller.toastTraceDeleted'));
      await Promise.all([loadTraces(), loadApps()]);
    } else {
      toast.error(res?.error || t('appUninstaller.toastActionFailed'));
    }
  };

  const handleOpenTracesFolder = async () => {
    await bridgeRequest('appUninstaller.openTracesFolder', undefined, { silent: true });
  };

  const handleOpenTraceSource = async (url?: string) => {
    if (!url) return;
    const res = await bridgeRequest<{ success?: boolean; error?: string }>(
      'appUninstaller.openSourceUrl',
      { url },
      { silent: true },
    );
    if (!res?.success) {
      toast.error(res?.error || t('appUninstaller.traceSourceOpenFailed'));
    }
  };

  const handleCopyTraceSource = async (url?: string) => {
    if (!url) return;
    try {
      await navigator.clipboard.writeText(url);
      toast.success(t('appUninstaller.traceSourceCopied'));
    } catch {
      toast.error(t('appUninstaller.traceSourceOpenFailed'));
    }
  };

  const activeScanTrace = useMemo(() => {
    if (!scanResult?.hasTrace) return null;
    return traces.find((tr) => tr.appId === scanResult.appId) || null;
  }, [scanResult, traces]);

  const monitorActive =
    monitorState.status === 'snapshotting' ||
    monitorState.status === 'monitoring' ||
    monitorState.status === 'diffing';

  const openContextMenu = (e: ReactMouseEvent, app: InstalledAppItem) => {
    e.preventDefault();
    e.stopPropagation();
    setSelectedId(app.id);
    const menuW = 232;
    const menuH = 340;
    const x = Math.min(e.clientX, window.innerWidth - menuW - 8);
    const y = Math.min(e.clientY, window.innerHeight - menuH - 8);
    setContextMenu({ x: Math.max(8, x), y: Math.max(8, y), app });
  };

  const toggleLeftoverItem = (id: string) => {
    setCheckedIds((prev) => {
      const next = new Set(prev);
      if (next.has(id)) next.delete(id);
      else next.add(id);
      return next;
    });
  };

  const toggleLeftoverGroup = (items: LeftoverItem[], checked: boolean) => {
    setCheckedIds((prev) => {
      const next = new Set(prev);
      for (const item of items) {
        if (checked) next.add(item.id);
        else next.delete(item.id);
      }
      return next;
    });
  };

  const sortIndicator = (field: AppSortField) =>
    sortField === field ? (sortDesc ? <ArrowDown size={13} /> : <ArrowUp size={13} />) : null;

  const win32Count = apps.filter((a) => a.source === 'win32').length;
  const msixCount = apps.filter((a) => a.source === 'msix').length;

  return (
    <div className="au-shell" onClick={() => setContextMenu(null)}>
      <WindowResizeHandles method="appUninstaller.startResize" showMaximizedCheck={false} />
      <AppToaster theme={theme} />

      {/* Custom Frameless Liquid-Glass Title Bar */}
      <header className="au-titlebar">
        <div
          className="au-titlebar__left"
          onMouseDown={(e) => {
            if (e.button === 0 && e.detail === 1) {
              void bridgeRequest('appUninstaller.dragMove', undefined, { silent: true });
            }
          }}
          onDoubleClick={() => void bridgeRequest('appUninstaller.toggleMaximizeWindow', undefined, { silent: true })}
          onContextMenu={(e) => {
            e.preventDefault();
            void bridgeRequest(
              'appUninstaller.showSystemMenu',
              { x: e.screenX, y: e.screenY },
              { silent: true },
            );
          }}
        >
          <span className="au-brand-badge">
            <Trash2 size={14} strokeWidth={2.3} />
          </span>
          <span className="au-titlebar__title">{t('appUninstaller.windowTitle')}</span>
          {isElevated && (
            <span className="au-admin-pill">
              <Shield size={12} />
              {t('appUninstaller.adminBadge')}
            </span>
          )}
        </div>

        <div className="au-titlebar__controls">
          <button
            type="button"
            className="au-win-btn"
            aria-label={t('appUninstaller.minimizeBtn')}
            onClick={() => void bridgeRequest('appUninstaller.minimizeWindow', undefined, { silent: true })}
          >
            <Minus size={15} />
          </button>
          <button
            type="button"
            className="au-win-btn"
            aria-label={isMaximized ? t('appUninstaller.restoreBtn') : t('appUninstaller.maximizeBtn')}
            onClick={() => void bridgeRequest('appUninstaller.toggleMaximizeWindow', undefined, { silent: true })}
          >
            <Square size={12} />
          </button>
          <button
            type="button"
            className="au-win-btn au-win-btn--close"
            aria-label={t('appUninstaller.closeBtn')}
            onClick={() => void bridgeRequest('appUninstaller.closeWindow', undefined, { silent: true })}
          >
            <X size={15} />
          </button>
        </div>
      </header>

      {/* Toolbar */}
      <div className="au-toolbar">
        <div className="au-toolbar__group">
          <div className="au-segmented" role="tablist">
            <button
              type="button"
              className={`au-segmented__btn${sourceFilter === 'all' ? ' au-segmented__btn--active' : ''}`}
              onClick={() => setSourceFilter('all')}
            >
              {t('appUninstaller.tabAll', { count: apps.length })}
            </button>
            <button
              type="button"
              className={`au-segmented__btn${sourceFilter === 'win32' ? ' au-segmented__btn--active' : ''}`}
              onClick={() => setSourceFilter('win32')}
            >
              {t('appUninstaller.tabDesktop', { count: win32Count })}
            </button>
            <button
              type="button"
              className={`au-segmented__btn${sourceFilter === 'msix' ? ' au-segmented__btn--active' : ''}`}
              onClick={() => setSourceFilter('msix')}
            >
              {t('appUninstaller.tabStore', { count: msixCount })}
            </button>
          </div>

          <div className="au-search-wrap">
            <Search size={14} className="au-search-icon" />
            <input
              ref={searchInputRef}
              type="text"
              className="au-search-input"
              placeholder={t('appUninstaller.searchPlaceholder')}
              value={searchQuery}
              onChange={(e) => setSearchQuery(e.target.value)}
            />
            {searchQuery && (
              <button
                type="button"
                className="au-search-clear"
                aria-label={t('appUninstaller.clearSearch')}
                onClick={() => setSearchQuery('')}
              >
                <X size={13} />
              </button>
            )}
          </div>
        </div>

        <div className="au-toolbar__group" style={{ position: 'relative' }}>
          <button
            type="button"
            className={`au-btn${monitorActive ? ' au-btn--active' : ''}`}
            disabled={monitorActive}
            onClick={() => void handleStartInstallMonitor()}
          >
            <Radar size={14} className={monitorActive ? 'au-spin' : ''} />
            {t('appUninstaller.monitorInstallBtn')}
          </button>

          <button
            type="button"
            className={`au-btn${config.showSystemComponents || config.showUpdates ? ' au-btn--active' : ''}`}
            onClick={(e) => {
              e.stopPropagation();
              setShowFilters((prev) => !prev);
              setShowExportMenu(false);
            }}
          >
            <Filter size={14} />
            {t('appUninstaller.filterBtn')}
          </button>

          {showFilters && (
            <div
              className="au-menu"
              style={{ position: 'absolute', top: '40px', right: '110px' }}
              onClick={(e) => e.stopPropagation()}
            >
              <button
                type="button"
                className="au-menu__item"
                onClick={() => void toggleConfigFlag('showSystemComponents')}
              >
                <input type="checkbox" readOnly checked={config.showSystemComponents} />
                {t('appUninstaller.showSystemComponents')}
              </button>
              <button
                type="button"
                className="au-menu__item"
                onClick={() => void toggleConfigFlag('showUpdates')}
              >
                <input type="checkbox" readOnly checked={config.showUpdates} />
                {t('appUninstaller.showUpdates')}
              </button>
            </div>
          )}

          <button
            type="button"
            className="au-btn"
            onClick={(e) => {
              e.stopPropagation();
              setShowExportMenu((prev) => !prev);
              setShowFilters(false);
            }}
          >
            <Download size={14} />
            {t('appUninstaller.exportBtn')}
          </button>

          {showExportMenu && (
            <div
              className="au-menu"
              style={{ position: 'absolute', top: '40px', right: '42px', minWidth: '170px' }}
              onClick={(e) => e.stopPropagation()}
            >
              <button type="button" className="au-menu__item" onClick={() => void handleExport('html')}>
                {t('appUninstaller.exportHtml')}
              </button>
              <button type="button" className="au-menu__item" onClick={() => void handleExport('csv')}>
                {t('appUninstaller.exportCsv')}
              </button>
              <div className="au-menu__sep" />
              <button type="button" className="au-menu__item" onClick={() => void handleOpenBackups()}>
                <FolderOpen size={14} />
                {t('appUninstaller.openBackupsBtn')}
              </button>
              <button
                type="button"
                className="au-menu__item"
                onClick={() => {
                  setShowExportMenu(false);
                  void loadTraces();
                  setShowTracesModal(true);
                }}
              >
                <ScrollText size={14} />
                {t('appUninstaller.viewTracesBtn', { count: traces.length })}
              </button>
            </div>
          )}

          <button
            type="button"
            className="au-btn"
            disabled={loading}
            onClick={() => void loadApps()}
          >
            <RefreshCw size={14} className={loading ? 'au-spin' : ''} />
            {t('appUninstaller.refreshBtn')}
          </button>
        </div>
      </div>

      {/* Live Install Monitor Banner (shown only during active tracking) */}
      {monitorActive && (
        <div className="au-monitor-banner">
          <div className="au-monitor-banner__info">
            <span className="au-pulse-dot" />
            <span className="au-monitor-banner__title">
              {monitorState.status === 'snapshotting'
                ? t('appUninstaller.monitorStatusSnapshotting', { name: monitorState.installerName })
                : monitorState.status === 'diffing'
                  ? t('appUninstaller.monitorStatusDiffing', { name: monitorState.installerName })
                  : t('appUninstaller.monitorStatusActive', { name: monitorState.installerName })}
            </span>
            <span className="au-mono au-muted">
              {t('appUninstaller.monitorStats', {
                events: monitorState.rawEventCount,
                sec: Math.max(0, Math.floor(monitorState.elapsedMs / 1000)),
              })}
            </span>
            {monitorState.overflowed && (
              <span className="au-tag au-tag--medium">{t('appUninstaller.monitorOverflowBadge')}</span>
            )}
          </div>
          <div className="au-monitor-banner__actions">
            <button
              type="button"
              className="au-btn au-btn--primary"
              disabled={monitorState.status !== 'monitoring'}
              onClick={() => void handleFinishMonitor()}
            >
              {t('appUninstaller.monitorFinishBtn')}
            </button>
            <button
              type="button"
              className="au-btn"
              disabled={monitorState.status === 'diffing'}
              onClick={() => void handleCancelMonitor()}
            >
              {t('appUninstaller.cancelBtn')}
            </button>
          </div>
        </div>
      )}

      {/* App List Table */}
      <div className="au-table-scroll">
        {loading && apps.length === 0 ? (
          <div className="au-empty">
            <RefreshCw size={22} className="au-spin" />
            <span>{t('appUninstaller.loadingApps')}</span>
          </div>
        ) : displayedApps.length === 0 ? (
          <div className="au-empty">
            <Package size={26} />
            <span>{t('appUninstaller.emptyApps')}</span>
          </div>
        ) : (
          <table className="au-table">
            <thead>
              <tr>
                <th className="au-col-name" onClick={() => handleSort('name')}>
                  <span className="au-th-inner">{t('appUninstaller.colName')} {sortIndicator('name')}</span>
                </th>
                <th className="au-col-pub" onClick={() => handleSort('publisher')}>
                  <span className="au-th-inner">{t('appUninstaller.colPublisher')} {sortIndicator('publisher')}</span>
                </th>
                <th className="au-col-size" onClick={() => handleSort('size')}>
                  <span className="au-th-inner">{t('appUninstaller.colSize')} {sortIndicator('size')}</span>
                </th>
                <th className="au-col-date" onClick={() => handleSort('installDate')}>
                  <span className="au-th-inner">{t('appUninstaller.colInstallDate')} {sortIndicator('installDate')}</span>
                </th>
                <th className="au-col-ver" onClick={() => handleSort('version')}>
                  <span className="au-th-inner">{t('appUninstaller.colVersion')} {sortIndicator('version')}</span>
                </th>
                <th className="au-col-arch">{t('appUninstaller.colArch')}</th>
              </tr>
            </thead>
            <tbody>
              {displayedApps.map((app) => {
                const iconUri = icons[app.id];
                const isSelected = app.id === selectedId;
                return (
                  <tr
                    key={app.id}
                    className={`au-row${isSelected ? ' au-row--selected' : ''}`}
                    onClick={() => setSelectedId(app.id)}
                    onContextMenu={(e) => openContextMenu(e, app)}
                    onDoubleClick={() => {
                      if (!app.isNonRemovable) setConfirmState({ mode: 'uninstall', app });
                    }}
                  >
                    <td>
                      <div className="au-name-cell">
                        {iconUri ? (
                          <img src={iconUri} alt="" className="au-app-icon" />
                        ) : (
                          <span className="au-app-icon-fallback">
                            <Package size={13} />
                          </span>
                        )}
                        <span className="au-app-name" title={app.name}>{app.name}</span>
                        {app.source === 'msix' && (
                          <span className="au-tag au-tag--msix">{t('appUninstaller.badgeStore')}</span>
                        )}
                        {app.hasTrace && (
                          <span className="au-tag au-tag--trace">{t('appUninstaller.badgeTraced')}</span>
                        )}
                        {app.isOrphaned && (
                          <span className="au-tag au-tag--orphan">{t('appUninstaller.badgeOrphaned')}</span>
                        )}
                      </div>
                    </td>
                    <td className="au-muted" title={app.publisher}>{app.publisher || '—'}</td>
                    <td className="au-mono au-muted">{formatBytes(app.estimatedSizeBytes)}</td>
                    <td
                      className="au-mono au-muted"
                      title={
                        app.installTimestamp && app.installTimestamp > 0
                          ? new Date(app.installTimestamp).toLocaleString()
                          : app.installDate || undefined
                      }
                    >
                      {app.installDate || '—'}
                    </td>
                    <td className="au-mono au-muted" title={app.version}>{app.version || '—'}</td>
                    <td className="au-mono au-muted">{app.arch || '—'}</td>
                  </tr>
                );
              })}
            </tbody>
          </table>
        )}
      </div>

      {/* Status Footer */}
      <footer className="au-statusbar">
        <div className="au-statusbar__meta">
          <span>{t('appUninstaller.statusCount', { count: displayedApps.length })}</span>
          <span>{t('appUninstaller.statusTotalSize', { size: formatBytes(totalSizeBytes) })}</span>
          {elapsedMs > 0 && (
            <span className="au-muted">{t('appUninstaller.statusScanTime', { ms: elapsedMs })}</span>
          )}
          {busyMessage && <span style={{ color: 'var(--primary)' }}>{busyMessage}</span>}
        </div>
        <div className="au-statusbar__actions">
          {selectedApp && (
            <>
              <button
                type="button"
                className="au-btn"
                disabled={scanningLeftovers || Boolean(busyMessage)}
                onClick={() => void startLeftoverScan(selectedApp)}
              >
                <Archive size={14} />
                {t('appUninstaller.actionScanLeftovers')}
              </button>
              <button
                type="button"
                className="au-btn au-btn--danger"
                disabled={selectedApp.isNonRemovable || Boolean(busyMessage)}
                onClick={() => setConfirmState({ mode: 'uninstall', app: selectedApp })}
              >
                <Trash2 size={14} />
                {t('appUninstaller.actionUninstall')}
              </button>
            </>
          )}
        </div>
      </footer>

      {/* Context Menu */}
      {contextMenu && (
        <div
          className="au-menu"
          style={{ left: `${contextMenu.x}px`, top: `${contextMenu.y}px` }}
          onClick={(e) => e.stopPropagation()}
        >
          <button
            type="button"
            className="au-menu__item au-menu__item--danger"
            disabled={contextMenu.app.isNonRemovable}
            onClick={() => {
              setConfirmState({ mode: 'uninstall', app: contextMenu.app });
              setContextMenu(null);
            }}
          >
            <Trash2 size={14} />
            {t('appUninstaller.actionUninstall')}
          </button>
          {contextMenu.app.canQuietUninstall && (
            <button
              type="button"
              className="au-menu__item"
              onClick={() => {
                setConfirmState({ mode: 'quiet', app: contextMenu.app });
                setContextMenu(null);
              }}
            >
              <Zap size={14} />
              {t('appUninstaller.actionQuietUninstall')}
            </button>
          )}
          <button
            type="button"
            className="au-menu__item au-menu__item--danger"
            disabled={contextMenu.app.isNonRemovable}
            onClick={() => {
              setConfirmState({ mode: 'force', app: contextMenu.app });
              setContextMenu(null);
            }}
          >
            <AlertTriangle size={14} />
            {t('appUninstaller.actionForceRemove')}
          </button>
          <button
            type="button"
            className="au-menu__item"
            onClick={() => {
              const target = contextMenu.app;
              setContextMenu(null);
              void startLeftoverScan(target);
            }}
          >
            <Archive size={14} />
            {t('appUninstaller.actionScanLeftovers')}
          </button>
          <div className="au-menu__sep" />
          <button
            type="button"
            className="au-menu__item"
            disabled={!contextMenu.app.installLocation}
            onClick={() => {
              const target = contextMenu.app;
              setContextMenu(null);
              void handleOpenFolder(target);
            }}
          >
            <FolderOpen size={14} />
            {t('appUninstaller.actionOpenFolder')}
          </button>
          <button
            type="button"
            className="au-menu__item"
            disabled={contextMenu.app.source !== 'win32'}
            onClick={() => {
              const target = contextMenu.app;
              setContextMenu(null);
              void handleOpenReg(target);
            }}
          >
            <Database size={14} />
            {t('appUninstaller.actionOpenRegistry')}
          </button>
          <button
            type="button"
            className="au-menu__item"
            onClick={() => {
              const target = contextMenu.app;
              setContextMenu(null);
              void handleSearchOnline(target);
            }}
          >
            <Globe size={14} />
            {t('appUninstaller.actionSearchOnline')}
          </button>
          <div className="au-menu__sep" />
          <button
            type="button"
            className="au-menu__item"
            onClick={() => {
              const name = contextMenu.app.name;
              setContextMenu(null);
              void handleCopyText(name);
            }}
          >
            <Copy size={14} />
            {t('appUninstaller.actionCopyName')}
          </button>
          {contextMenu.app.installLocation && (
            <button
              type="button"
              className="au-menu__item"
              onClick={() => {
                const p = contextMenu.app.installLocation;
                setContextMenu(null);
                void handleCopyText(p);
              }}
            >
              <ExternalLink size={14} />
              {t('appUninstaller.actionCopyPath')}
            </button>
          )}
          {contextMenu.app.source === 'win32' && (
            <button
              type="button"
              className="au-menu__item au-menu__item--danger"
              onClick={() => {
                setConfirmState({ mode: 'removeEntry', app: contextMenu.app });
                setContextMenu(null);
              }}
            >
              <HardDrive size={14} />
              {t('appUninstaller.actionRemoveEntry')}
            </button>
          )}
        </div>
      )}

      {/* Confirmation Dialog */}
      {confirmState && (
        <div className="au-modal-backdrop" onClick={() => setConfirmState(null)}>
          <div className="au-modal au-modal--compact" onClick={(e) => e.stopPropagation()}>
            <div className="au-modal__header">
              <div>
                <h2 className="au-modal__title">
                  {confirmState.mode === 'force'
                    ? t('appUninstaller.confirmForceTitle')
                    : confirmState.mode === 'removeEntry'
                      ? t('appUninstaller.confirmRemoveEntryTitle')
                      : t('appUninstaller.confirmUninstallTitle')}
                </h2>
                <p className="au-modal__subtitle">{confirmState.app.name}</p>
              </div>
              <button type="button" className="au-win-btn" onClick={() => setConfirmState(null)}>
                <X size={15} />
              </button>
            </div>
            <div className="au-modal__body">
              <p style={{ margin: 0, fontSize: '0.88rem', lineHeight: 1.55, color: 'var(--text-secondary)' }}>
                {confirmState.mode === 'force'
                  ? t('appUninstaller.confirmForceDesc')
                  : confirmState.mode === 'removeEntry'
                    ? t('appUninstaller.confirmRemoveEntryDesc')
                    : confirmState.mode === 'quiet'
                      ? t('appUninstaller.confirmQuietDesc')
                      : t('appUninstaller.confirmUninstallDesc')}
              </p>
            </div>
            <div className="au-modal__footer" style={{ justifyContent: 'flex-end' }}>
              <button type="button" className="au-btn" onClick={() => setConfirmState(null)}>
                {t('appUninstaller.cancelBtn')}
              </button>
              <button
                type="button"
                className="au-btn au-btn--danger"
                onClick={() => void executeConfirmedAction()}
              >
                {confirmState.mode === 'force'
                  ? t('appUninstaller.actionForceRemove')
                  : confirmState.mode === 'removeEntry'
                    ? t('appUninstaller.actionRemoveEntry')
                    : t('appUninstaller.actionUninstall')}
              </button>
            </div>
          </div>
        </div>
      )}

      {/* Leftover Review & Safe Cleanup Modal */}
      {scanResult && (
        <div
          className="au-modal-backdrop"
          onClick={() => {
            if (!cleaningLeftovers) {
              setScanResult(null);
              setCleanupResult(null);
            }
          }}
        >
          <div className="au-modal" onClick={(e) => e.stopPropagation()}>
            <div className="au-modal__header">
              <div>
                <h2 className="au-modal__title">
                  {t('appUninstaller.leftoversTitle', { name: scanResult.appName })}
                </h2>
                <p className="au-modal__subtitle">
                  {t('appUninstaller.leftoversSummary', {
                    count: scanResult.items.length,
                    size: formatBytes(scanResult.totalBytes),
                    ms: scanResult.elapsedMs,
                  })}
                  {scanResult.hasTrace && (scanResult.traceItemCount || 0) > 0 && (
                    <span>
                      {' '}
                      {t('appUninstaller.leftoversTraceSuffix', { count: scanResult.traceItemCount || 0 })}
                    </span>
                  )}
                </p>
                {activeScanTrace && (activeScanTrace.sourceDomain || activeScanTrace.sourceUrl) && (
                  <div className="au-source-row">
                    <span className="au-tag au-tag--source">
                      <Download size={11} />
                      {activeScanTrace.sourceDomain || t('appUninstaller.traceSourceDownloader')}
                    </span>
                    <button
                      type="button"
                      className="au-source-link-btn"
                      onClick={() => void handleOpenTraceSource(activeScanTrace.sourcePageUrl || activeScanTrace.sourceUrl)}
                    >
                      <ExternalLink size={11} />
                      {t('appUninstaller.traceSourceOpenBtn')}
                    </button>
                  </div>
                )}
              </div>
              <button
                type="button"
                className="au-win-btn"
                disabled={cleaningLeftovers}
                onClick={() => {
                  setScanResult(null);
                  setCleanupResult(null);
                }}
              >
                <X size={15} />
              </button>
            </div>

            <div className="au-modal__body">
              {cleanupResult && (
                <div className="au-lock-card">
                  <div style={{ fontSize: '0.88rem', fontWeight: 600 }}>
                    {t('appUninstaller.cleanupReportSummary', {
                      deleted: cleanupResult.deletedCount,
                      locked: cleanupResult.lockedCount,
                      failed: cleanupResult.failedCount,
                      skipped: cleanupResult.skippedCount,
                    })}
                  </div>
                  {cleanupResult.backupRegPath && (
                    <div className="au-mono" style={{ fontSize: '0.83rem', color: 'var(--text-secondary)' }}>
                      {t('appUninstaller.backupSavedAt', { path: cleanupResult.backupRegPath })}
                    </div>
                  )}
                  {cleanupResult.items
                    .filter((o) => o.status === 'locked' || o.status === 'failed')
                    .map((outcome) => (
                      <div key={outcome.id} className="au-leftover-row" style={{ padding: '6px 0' }}>
                        <div className="au-leftover-row__info">
                          <span className="au-leftover-row__path">{outcome.path}</span>
                          <span className="au-muted" style={{ fontSize: '0.83rem' }}>
                            {outcome.error}
                          </span>
                          {outcome.lockedBy.map((proc) => (
                            <div key={proc.pid} className="au-lock-proc">
                              <span>
                                <LockOpen size={12} style={{ verticalAlign: '-2px', marginRight: '5px' }} />
                                {proc.displayName || proc.exeName} (PID {proc.pid})
                              </span>
                              <div style={{ display: 'flex', gap: '6px' }}>
                                {proc.risk === 'explorer' ? (
                                  <button
                                    type="button"
                                    className="au-btn"
                                    style={{ height: '28px', padding: '0 8px' }}
                                    onClick={() => void handleRestartExplorer()}
                                  >
                                    {t('appUninstaller.restartExplorerBtn')}
                                  </button>
                                ) : proc.risk === 'normal' ? (
                                  <button
                                    type="button"
                                    className="au-btn au-btn--danger"
                                    style={{ height: '28px', padding: '0 8px' }}
                                    onClick={() => void handleTerminateLock(proc.pid)}
                                  >
                                    {t('appUninstaller.unlockProcBtn')}
                                  </button>
                                ) : null}
                              </div>
                            </div>
                          ))}
                          {outcome.kind !== 'reg_key' &&
                            outcome.kind !== 'reg_value' &&
                            outcome.kind !== 'task' &&
                            outcome.kind !== 'service' && (
                            <div style={{ marginTop: '4px' }}>
                              <button
                                type="button"
                                className="au-btn"
                                style={{ height: '28px', padding: '0 8px' }}
                                onClick={() => void handleScheduleRebootDelete(outcome.path)}
                              >
                                {t('appUninstaller.deleteOnRebootBtn')}
                              </button>
                            </div>
                          )}
                        </div>
                      </div>
                    ))}
                </div>
              )}

              {scanResult.items.length === 0 ? (
                <div className="au-empty" style={{ padding: '32px 12px' }}>
                  <span>{t('appUninstaller.toastNoLeftovers', { name: scanResult.appName })}</span>
                </div>
              ) : (
                leftoverGroups.map((group) => {
                  const allChecked = group.items.every((item) => checkedIds.has(item.id));
                  return (
                    <section key={group.category} className="au-leftover-group">
                      <div className="au-leftover-group__head">
                        <label className="au-check-label">
                          <input
                            type="checkbox"
                            checked={allChecked}
                            onChange={(e) => toggleLeftoverGroup(group.items, e.target.checked)}
                          />
                          <span>{t(`appUninstaller.cat_${group.category}` as never, group.category)}</span>
                          <span className="au-muted">({group.items.length})</span>
                        </label>
                        {group.totalBytes > 0 && (
                          <span className="au-mono au-muted">{formatBytes(group.totalBytes)}</span>
                        )}
                      </div>
                      {group.items.map((item) => (
                        <div key={item.id} className="au-leftover-row">
                          <input
                            type="checkbox"
                            style={{ marginTop: '3px' }}
                            checked={checkedIds.has(item.id)}
                            onChange={() => toggleLeftoverItem(item.id)}
                          />
                          <div className="au-leftover-row__info">
                            <span className="au-leftover-row__path">
                              {item.path}
                              {item.valueName ? `  ->  ${item.valueName}` : ''}
                            </span>
                            <div className="au-leftover-row__meta">
                              <span className={`au-tag au-tag--${item.confidence}`}>
                                {t(`appUninstaller.conf_${item.confidence}` as never, item.confidence)}
                              </span>
                              {item.reason === 'install_trace' && (
                                <span className="au-tag au-tag--trace">
                                  {t('appUninstaller.badgeTraceItem')}
                                </span>
                              )}
                              {item.requiresAdmin && (
                                <span className="au-tag au-tag--admin">
                                  {t('appUninstaller.adminBadge')}
                                </span>
                              )}
                              {item.sizeBytes > 0 && (
                                <span className="au-mono">{formatBytes(item.sizeBytes)}</span>
                              )}
                            </div>
                          </div>
                        </div>
                      ))}
                    </section>
                  );
                })
              )}
            </div>

            <div className="au-modal__footer">
              <div style={{ display: 'flex', alignItems: 'center', gap: '16px', flexWrap: 'wrap' }}>
                <label className="au-check-label">
                  <input
                    type="checkbox"
                    checked={useRecycleBin}
                    onChange={(e) => setUseRecycleBin(e.target.checked)}
                  />
                  {t('appUninstaller.optRecycleBin')}
                </label>
                <label className="au-check-label">
                  <input
                    type="checkbox"
                    checked={createRegBackup}
                    onChange={(e) => setCreateRegBackup(e.target.checked)}
                  />
                  {t('appUninstaller.optRegBackup')}
                </label>
              </div>
              <div style={{ display: 'flex', alignItems: 'center', gap: '8px' }}>
                <button
                  type="button"
                  className="au-btn"
                  disabled={cleaningLeftovers}
                  onClick={() => {
                    setScanResult(null);
                    setCleanupResult(null);
                  }}
                >
                  {t('appUninstaller.closeBtn')}
                </button>
                <button
                  type="button"
                  className="au-btn au-btn--danger"
                  disabled={cleaningLeftovers || checkedIds.size === 0}
                  onClick={() => void executeCleanup()}
                >
                  {cleaningLeftovers ? <RefreshCw size={14} className="au-spin" /> : <Trash2 size={14} />}
                  {t('appUninstaller.cleanSelectedBtn', { count: checkedIds.size })}
                </button>
              </div>
            </div>
          </div>
        </div>
      )}

      {/* Saved Install Traces Modal */}
      {showTracesModal && (
        <div className="au-modal-backdrop" onClick={() => setShowTracesModal(false)}>
          <div className="au-modal au-modal--compact" style={{ width: 'min(640px, 94vw)' }} onClick={(e) => e.stopPropagation()}>
            <div className="au-modal__header">
              <div>
                <h2 className="au-modal__title">{t('appUninstaller.tracesModalTitle')}</h2>
                <p className="au-modal__subtitle">{t('appUninstaller.tracesModalSubtitle')}</p>
              </div>
              <button type="button" className="au-win-btn" onClick={() => setShowTracesModal(false)}>
                <X size={15} />
              </button>
            </div>
            <div className="au-modal__body">
              {traces.length === 0 ? (
                <div className="au-empty" style={{ padding: '28px 12px' }}>
                  <Radar size={22} />
                  <span>{t('appUninstaller.tracesEmpty')}</span>
                </div>
              ) : (
                traces.map((tr) => {
                  const sourceOpenUrl = tr.sourcePageUrl || tr.sourceUrl || '';
                  const hasSource = tr.sourceType === 'downloader' || Boolean(tr.sourceDomain || sourceOpenUrl);
                  return (
                    <div key={tr.traceId} className="au-trace-row">
                      <div className="au-leftover-row__info">
                        <span className="au-app-name">{tr.appName || tr.traceId}</span>
                        <div className="au-leftover-row__meta">
                          <span className="au-mono">{tr.createdAt}</span>
                          <span>{t('appUninstaller.traceItemCountLabel', { count: tr.itemCount })}</span>
                          {hasSource && (
                            <span className="au-tag au-tag--source">
                              <Download size={11} />
                              {tr.sourceDomain
                                ? `${t('appUninstaller.traceSourceDownloader')} · ${tr.sourceDomain}`
                                : t('appUninstaller.traceSourceDownloader')}
                            </span>
                          )}
                          {tr.sourceBrowser && (
                            <span className="au-tag au-tag--browser">{tr.sourceBrowser}</span>
                          )}
                          {tr.overflowed && (
                            <span className="au-tag au-tag--medium">{t('appUninstaller.monitorOverflowBadge')}</span>
                          )}
                        </div>
                      </div>
                      <div className="au-trace-actions">
                        {sourceOpenUrl && (
                          <>
                            <button
                              type="button"
                              className="au-btn"
                              style={{ height: '30px', padding: '0 9px' }}
                              title={t('appUninstaller.traceSourceOpenBtn')}
                              aria-label={t('appUninstaller.traceSourceOpenBtn')}
                              onClick={() => void handleOpenTraceSource(sourceOpenUrl)}
                            >
                              <ExternalLink size={13} />
                            </button>
                            <button
                              type="button"
                              className="au-btn"
                              style={{ height: '30px', padding: '0 9px' }}
                              title={t('appUninstaller.traceSourceCopyBtn')}
                              aria-label={t('appUninstaller.traceSourceCopyBtn')}
                              onClick={() => void handleCopyTraceSource(tr.sourceUrl || sourceOpenUrl)}
                            >
                              <Copy size={13} />
                            </button>
                          </>
                        )}
                        <button
                          type="button"
                          className="au-btn au-btn--danger"
                          style={{ height: '30px', padding: '0 9px' }}
                          aria-label={t('appUninstaller.deleteTraceBtn')}
                          onClick={() => void handleDeleteTrace(tr.traceId)}
                        >
                          <Trash2 size={13} />
                        </button>
                      </div>
                    </div>
                  );
                })
              )}
            </div>
            <div className="au-modal__footer">
              <button type="button" className="au-btn" onClick={() => void handleOpenTracesFolder()}>
                <FolderOpen size={14} />
                {t('appUninstaller.openTracesFolderBtn')}
              </button>
              <button type="button" className="au-btn" onClick={() => setShowTracesModal(false)}>
                {t('appUninstaller.closeBtn')}
              </button>
            </div>
          </div>
        </div>
      )}
    </div>
  );
};

export default AppUninstallerApp;
