/* ─────────────────────────────────────────────────────────────────────────────
 * DownloaderApp.tsx — 独立无边框 Apple 液态玻璃下载管理器窗口
 * ───────────────────────────────────────────────────────────────────────────── */

import { useCallback, useEffect, useMemo, useRef, useState, type FC } from 'react';
import {
  ArrowUpDown,
  Check,
  CheckCircle2,
  ChevronDown,
  Clock,
  Copy,
  Download,
  ExternalLink,
  File,
  FileArchive,
  FileText,
  Film,
  FolderOpen,
  Gauge,
  Globe,
  Info,
  LayoutGrid,
  Link2,
  Minus,
  Music,
  Package,
  Pause,
  Play,
  Plus,
  Radar,
  Search,
  ShieldCheck,
  Square,
  Trash2,
  X,
  AlertTriangle,
} from 'lucide-react';
import { useTranslation } from 'react-i18next';
import { bridgeRequest, useBridgeEvent } from './hooks/useBridge';
import {
  calcProgressPercent,
  formatBytes,
  formatEta,
  formatSpeed,
  isTrackableInstallerFile,
  type BrowserHandoffPayload,
  type BrowserIntegrationStatus,
  type CategoryResolution,
  type ChecksumResult,
  type DownloaderStateSnapshot,
  type DownloadTaskRecord,
  type ProbeResult,
  type TaskCompletedEvent,
} from './downloader/types';
import './DownloaderApp.css';

type FilterTab = 'all' | 'active' | 'completed' | 'failed';
type SortMode = 'newest' | 'oldest' | 'sizeDesc' | 'nameAsc';
type FileIconKind = 'documents' | 'compressed' | 'programs' | 'video' | 'music' | 'other';

function isTaskActiveStatus(status: DownloadTaskRecord['status']): boolean {
  return (
    status === 'queued' ||
    status === 'probing' ||
    status === 'downloading' ||
    status === 'verifying' ||
    status === 'paused'
  );
}

function isTaskRunningStatus(status: DownloadTaskRecord['status']): boolean {
  return (
    status === 'downloading' ||
    status === 'probing' ||
    status === 'verifying' ||
    status === 'queued'
  );
}

function inferFileIconKind(task: DownloadTaskRecord): FileIconKind {
  if (
    task.categoryId === 'documents' ||
    task.categoryId === 'compressed' ||
    task.categoryId === 'programs' ||
    task.categoryId === 'video' ||
    task.categoryId === 'music'
  ) {
    return task.categoryId;
  }
  const ext = task.fileName.split('.').pop()?.toLowerCase() ?? '';
  if (/^(doc|docx|pdf|xls|xlsx|ppt|pptx|odt|ods|odp|csv|md|txt|epub|mobi|azw3|djvu|rtf)$/.test(ext)) {
    return 'documents';
  }
  if (/^(zip|rar|7z|tar|gz|bz2|xz|zst|tgz|tbz2|txz|lz|lz4|lzma|cab|iso|img|vhd|vhdx|vmdk|wim)$/.test(ext)) {
    return 'compressed';
  }
  if (/^(exe|msi|msix|msixbundle|appx|appxbundle|apk|apks|xapk|ipa|deb|rpm|dmg|pkg|run|jar|appimage)$/.test(ext)) {
    return 'programs';
  }
  if (/^(mp4|mkv|avi|mov|wmv|flv|webm|ogv|m4v|mpg|mpeg|ts|m2ts|mts)$/.test(ext)) {
    return 'video';
  }
  if (/^(mp3|wav|flac|aac|m4a|m4b|opus|ogg|wma|aiff|ape)$/.test(ext)) {
    return 'music';
  }
  return 'other';
}

function renderFileTypeIcon(kind: FileIconKind, size = 18) {
  switch (kind) {
    case 'documents':
      return <FileText size={size} />;
    case 'compressed':
      return <FileArchive size={size} />;
    case 'programs':
      return <Package size={size} />;
    case 'video':
      return <Film size={size} />;
    case 'music':
      return <Music size={size} />;
    default:
      return <File size={size} />;
  }
}

function extractSourceHost(rawUrl?: string): string {
  if (!rawUrl) return '';
  try {
    return new URL(rawUrl).hostname.replace(/^www\./i, '');
  } catch {
    return '';
  }
}

function pad2(n: number): string {
  return String(n).padStart(2, '0');
}

function formatTaskTime(
  ms: number | undefined,
  formatToday: (time: string) => string,
  formatYesterday: (time: string) => string,
): { short: string; full: string } | null {
  if (!ms || !Number.isFinite(ms) || ms <= 0) return null;
  const date = new Date(ms);
  const now = new Date();
  const timeStr = `${pad2(date.getHours())}:${pad2(date.getMinutes())}`;
  const full = date.toLocaleString();
  const startOfToday = new Date(now.getFullYear(), now.getMonth(), now.getDate()).getTime();
  const startOfYesterday = startOfToday - 86_400_000;
  if (ms >= startOfToday && ms < startOfToday + 86_400_000) {
    return { short: formatToday(timeStr), full };
  }
  if (ms >= startOfYesterday && ms < startOfToday) {
    return { short: formatYesterday(timeStr), full };
  }
  const datePrefix =
    date.getFullYear() === now.getFullYear()
      ? `${pad2(date.getMonth() + 1)}-${pad2(date.getDate())}`
      : `${date.getFullYear()}-${pad2(date.getMonth() + 1)}-${pad2(date.getDate())}`;
  return { short: `${datePrefix} ${timeStr}`, full };
}

export const DownloaderApp: FC = () => {
  const { t } = useTranslation();
  const [state, setState] = useState<DownloaderStateSnapshot | null>(null);
  const [filter, setFilter] = useState<FilterTab>('all');
  const [categoryFilter, setCategoryFilter] = useState<string>('all');
  const [searchQuery, setSearchQuery] = useState('');
  const [sortMode, setSortMode] = useState<SortMode>('newest');
  const [isMaximized, setIsMaximized] = useState(false);

  // Sort menu & browser takeover status
  const [showSortMenu, setShowSortMenu] = useState(false);
  const [browserStatus, setBrowserStatus] = useState<BrowserIntegrationStatus | null>(null);
  const sortWrapRef = useRef<HTMLDivElement | null>(null);
  const searchInputRef = useRef<HTMLInputElement | null>(null);

  // Add download modal + live probe + category routing
  const [showAddModal, setShowAddModal] = useState(false);
  const [addUrl, setAddUrl] = useState('');
  const [addFileName, setAddFileName] = useState('');
  const [addSaveDir, setAddSaveDir] = useState('');
  const [addCategoryId, setAddCategoryId] = useState('');
  const [addDirTouched, setAddDirTouched] = useState(false);
  const [addConnections, setAddConnections] = useState(8);
  const [addError, setAddError] = useState<string | null>(null);
  const [probing, setProbing] = useState(false);
  const [probeResult, setProbeResult] = useState<ProbeResult | null>(null);

  // Browser handoff confirmation modal (P0)
  const [handoff, setHandoff] = useState<BrowserHandoffPayload | null>(null);
  const [handoffFileName, setHandoffFileName] = useState('');
  const [handoffSaveDir, setHandoffSaveDir] = useState('');
  const [handoffCategoryId, setHandoffCategoryId] = useState('');
  const [handoffConnections, setHandoffConnections] = useState(8);
  const [handoffProbing, setHandoffProbing] = useState(false);

  // Remove confirmation modal (safe default: unchecked for completed files)
  const [removeTarget, setRemoveTarget] = useState<DownloadTaskRecord | null>(null);
  const [removeDeleteFile, setRemoveDeleteFile] = useState(false);

  // Refresh expired URL modal
  const [refreshTarget, setRefreshTarget] = useState<DownloadTaskRecord | null>(null);
  const [refreshUrlInput, setRefreshUrlInput] = useState('');
  const [refreshError, setRefreshError] = useState<string | null>(null);

  // Task details + checksum modal
  const [detailTaskId, setDetailTaskId] = useState<number | null>(null);
  const [checksumLoading, setChecksumLoading] = useState(false);
  const [checksumData, setChecksumData] = useState<ChecksumResult | null>(null);
  const [checksumError, setChecksumError] = useState<string | null>(null);
  const [expectedHash, setExpectedHash] = useState('');
  const [copiedKey, setCopiedKey] = useState<string | null>(null);

  // App Uninstaller Install Monitor integration (A + B + C)
  const [uninstallerEnabled, setUninstallerEnabled] = useState(true);
  const [monitorStatus, setMonitorStatus] = useState<string>('idle');
  const [completedInstallerPrompt, setCompletedInstallerPrompt] =
    useState<TaskCompletedEvent | null>(null);
  const [justCompletedTaskId, setJustCompletedTaskId] = useState<number | null>(null);
  const [trackNotice, setTrackNotice] = useState<{ tone: 'ok' | 'err'; text: string } | null>(null);
  const [startingTrack, setStartingTrack] = useState(false);
  const lastPromptedTaskIdRef = useRef<number | null>(null);

  const isMonitorBusy =
    monitorStatus === 'snapshotting' ||
    monitorStatus === 'monitoring' ||
    monitorStatus === 'diffing';

  const detailTask = useMemo(
    () => (detailTaskId !== null ? state?.tasks.find((x) => x.id === detailTaskId) ?? null : null),
    [state, detailTaskId],
  );

  const refreshState = useCallback(async () => {
    const snap = await bridgeRequest<DownloaderStateSnapshot>('downloader.getState', undefined, {
      silent: true,
    });
    if (snap && Array.isArray(snap.tasks)) {
      setState(snap);
    }
  }, []);

  const loadBrowserStatus = useCallback(async () => {
    const res = await bridgeRequest<BrowserIntegrationStatus>('downloader.browserStatus', undefined, {
      silent: true,
    });
    if (res && typeof res.nmhostFound === 'boolean') {
      setBrowserStatus(res);
    }
  }, []);

  useEffect(() => {
    let active = true;
    void bridgeRequest<DownloaderStateSnapshot>('downloader.getState', undefined, {
      silent: true,
    }).then((snap) => {
      if (active && snap && Array.isArray(snap.tasks)) {
        setState(snap);
      }
    });
    void bridgeRequest<{ isMaximized?: boolean }>('downloader.getWindowState', undefined, {
      silent: true,
    }).then((res) => {
      if (active && res && typeof res.isMaximized === 'boolean') {
        setIsMaximized(res.isMaximized);
      }
    });
    void bridgeRequest<BrowserIntegrationStatus>('downloader.browserStatus', undefined, {
      silent: true,
    }).then((res) => {
      if (active && res && typeof res.nmhostFound === 'boolean') {
        setBrowserStatus(res);
      }
    });
    void bridgeRequest<{ enabled?: boolean }>('appUninstaller.getConfig', undefined, {
      silent: true,
    }).then((cfg) => {
      if (active && cfg && typeof cfg.enabled === 'boolean') {
        setUninstallerEnabled(cfg.enabled);
      }
    });
    void bridgeRequest<{ status?: string }>('appUninstaller.getMonitorState', undefined, {
      silent: true,
    }).then((st) => {
      if (active && st && typeof st.status === 'string') {
        setMonitorStatus(st.status);
      }
    });
    return () => {
      active = false;
    };
  }, []);

  useEffect(() => {
    if (!trackNotice) return;
    const timer = window.setTimeout(() => setTrackNotice(null), 6000);
    return () => window.clearTimeout(timer);
  }, [trackNotice]);

  useEffect(() => {
    if (justCompletedTaskId === null) return;
    const timer = window.setTimeout(() => setJustCompletedTaskId(null), 10_000);
    return () => window.clearTimeout(timer);
  }, [justCompletedTaskId]);

  useBridgeEvent('appUninstaller:stateChanged', (raw: unknown) => {
    if (raw && typeof raw === 'object' && 'enabled' in raw) {
      setUninstallerEnabled(Boolean((raw as { enabled?: boolean }).enabled));
    }
  });

  useBridgeEvent('plugins:changed', (raw: unknown) => {
    if (raw && typeof raw === 'object') {
      const payload = raw as { id?: string; enabled?: boolean };
      if (payload.id === 'app_uninstaller' && typeof payload.enabled === 'boolean') {
        setUninstallerEnabled(payload.enabled);
      }
    }
  });

  useBridgeEvent('appUninstaller:monitorChanged', (raw: unknown) => {
    if (raw && typeof raw === 'object') {
      const st = (raw as { status?: string }).status;
      if (typeof st === 'string') {
        setMonitorStatus(st);
      }
    }
  });

  useBridgeEvent('downloader:taskCompleted', (raw: unknown) => {
    if (!raw || typeof raw !== 'object') return;
    const payload = raw as TaskCompletedEvent;
    if (!payload.savePath || !isTrackableInstallerFile(payload.fileName || payload.savePath)) {
      return;
    }
    if (!uninstallerEnabled || lastPromptedTaskIdRef.current === payload.id) {
      return;
    }
    lastPromptedTaskIdRef.current = payload.id;
    setCompletedInstallerPrompt(payload);
    setJustCompletedTaskId(payload.id);
  });

  useBridgeEvent('downloader:stateChanged', (raw: unknown) => {
    if (raw && typeof raw === 'object') {
      const snap = raw as DownloaderStateSnapshot;
      if (Array.isArray(snap.tasks)) {
        setState(snap);
      }
    }
  });

  useBridgeEvent('downloader:maximizedChanged', (raw: unknown) => {
    if (raw && typeof raw === 'object' && 'isMaximized' in raw) {
      setIsMaximized(Boolean((raw as { isMaximized?: boolean }).isMaximized));
    }
  });

  useBridgeEvent('downloader:browserHandoff', (raw: unknown) => {
    if (raw && typeof raw === 'object') {
      const payload = raw as BrowserHandoffPayload;
      if (payload.url) {
        setHandoff(payload);
        setHandoffFileName(payload.fileName || '');
        setHandoffSaveDir(payload.saveDir || state?.settings.default_save_dir || '');
        setHandoffCategoryId(payload.categoryId || '');
        setHandoffConnections(payload.maxConnections || 8);
      }
    }
  });

  const statusCounts = useMemo(() => {
    const tasks = state?.tasks ?? [];
    let active = 0;
    let completed = 0;
    let failed = 0;
    for (const task of tasks) {
      if (isTaskActiveStatus(task.status)) active += 1;
      else if (task.status === 'completed') completed += 1;
      else if (task.status === 'failed') failed += 1;
    }
    return { all: tasks.length, active, completed, failed };
  }, [state]);

  const pausableTasks = useMemo(
    () => (state?.tasks ?? []).filter((x) => isTaskRunningStatus(x.status)),
    [state],
  );

  const pausedTasks = useMemo(
    () => (state?.tasks ?? []).filter((x) => x.status === 'paused'),
    [state],
  );

  const statusScopedTasks = useMemo(() => {
    const tasks = state?.tasks ?? [];
    if (filter === 'active') return tasks.filter((x) => isTaskActiveStatus(x.status));
    if (filter === 'completed') return tasks.filter((x) => x.status === 'completed');
    if (filter === 'failed') return tasks.filter((x) => x.status === 'failed');
    return tasks;
  }, [state, filter]);

  const categoryItems = useMemo(() => {
    const counts = new Map<string, number>();
    for (const task of statusScopedTasks) {
      const kind = inferFileIconKind(task);
      counts.set(kind, (counts.get(kind) ?? 0) + 1);
    }
    const allKindsPresent = new Set((state?.tasks ?? []).map((tItem) => inferFileIconKind(tItem)));
    const order: FileIconKind[] = ['programs', 'compressed', 'documents', 'video', 'music', 'other'];
    return order
      .filter((kind) => kind !== 'other' || allKindsPresent.has('other') || categoryFilter === 'other')
      .map((kind) => ({
        id: kind,
        count: counts.get(kind) ?? 0,
      }));
  }, [statusScopedTasks, state, categoryFilter]);

  const filteredTasks = useMemo(() => {
    const q = searchQuery.trim().toLowerCase();
    const matched = statusScopedTasks.filter((task) => {
      if (categoryFilter !== 'all' && inferFileIconKind(task) !== categoryFilter) return false;
      if (q) {
        const host = extractSourceHost(task.finalUrl || task.url).toLowerCase();
        const name = task.fileName.toLowerCase();
        const cat = (task.categoryName ?? '').toLowerCase();
        if (!name.includes(q) && !host.includes(q) && !cat.includes(q)) return false;
      }
      return true;
    });
    const sorted = [...matched];
    sorted.sort((a, b) => {
      if (sortMode === 'nameAsc') {
        return a.fileName.localeCompare(b.fileName);
      }
      if (sortMode === 'sizeDesc') {
        return (b.size ?? b.downloaded) - (a.size ?? a.downloaded);
      }
      const ta = a.completedAtMs || a.createdAtMs || 0;
      const tb = b.completedAtMs || b.createdAtMs || 0;
      return sortMode === 'oldest' ? ta - tb : tb - ta;
    });
    return sorted;
  }, [statusScopedTasks, categoryFilter, searchQuery, sortMode]);

  const hasActiveFilters = filter !== 'all' || categoryFilter !== 'all' || searchQuery.trim().length > 0;
  const globalLimitKbps = state?.settings.global_speed_limit_kbps ?? 0;

  const resolveCategoryLabel = useCallback(
    (categoryId?: string, categoryName?: string) => {
      if (!categoryId) return categoryName || '';
      switch (categoryId) {
        case 'compressed':
          return t('downloader.category_compressed', categoryName || categoryId);
        case 'documents':
          return t('downloader.category_documents', categoryName || categoryId);
        case 'music':
          return t('downloader.category_music', categoryName || categoryId);
        case 'programs':
          return t('downloader.category_programs', categoryName || categoryId);
        case 'video':
          return t('downloader.category_video', categoryName || categoryId);
        default:
          return categoryName || categoryId;
      }
    },
    [t],
  );

  const resolveCategorySaveDirLocal = useCallback(
    (catId: string): string => {
      const defaultDir = state?.settings.default_save_dir || '';
      if (!catId) return defaultDir;
      const cat = state?.settings.categories?.find((c) => c.id === catId);
      if (!cat) return defaultDir;
      if (cat.saveDir && cat.saveDir.trim()) return cat.saveDir.trim();
      return defaultDir ? `${defaultDir}\\${cat.name}` : cat.name;
    },
    [state],
  );

  const syncAddCategoryByName = useCallback(
    async (candidateName: string) => {
      if (addDirTouched || !candidateName.trim()) return;
      const res = await bridgeRequest<{ ok?: boolean; data?: CategoryResolution }>(
        'downloader.resolveCategory',
        { fileName: candidateName.trim() },
        { silent: true },
      );
      if (res?.ok && res.data) {
        setAddCategoryId(res.data.categoryId || '');
        if (res.data.saveDir) {
          setAddSaveDir(res.data.saveDir);
        }
      }
    },
    [addDirTouched],
  );

  const handleOpenAddModal = () => {
    setAddUrl('');
    setAddFileName('');
    setAddSaveDir(state?.settings.default_save_dir || '');
    setAddCategoryId('');
    setAddDirTouched(false);
    setAddConnections(state?.settings.max_connections || 8);
    setAddError(null);
    setProbeResult(null);
    setProbing(false);
    setShowAddModal(true);
  };

  const handleProbeAddUrl = async () => {
    const trimmed = addUrl.trim();
    if (!trimmed) {
      setAddError(t('downloader.urlRequired', 'Please enter a valid HTTP/HTTPS/FTP URL'));
      return;
    }
    setAddError(null);
    setProbing(true);
    try {
      const res = await bridgeRequest<{ ok?: boolean; data?: ProbeResult; error?: string }>(
        'downloader.probe',
        { url: trimmed },
        { silent: true },
      );
      if (res?.ok && res.data) {
        setProbeResult(res.data);
        if (!addFileName.trim() && res.data.fileName) {
          setAddFileName(res.data.fileName);
        }
        if (res.data.fileName) {
          void syncAddCategoryByName(res.data.fileName);
        }
      } else {
        setProbeResult(null);
        setAddError(res?.error || t('downloader.probeFailed', 'Failed to probe URL'));
      }
    } finally {
      setProbing(false);
    }
  };

  const handleProbeHandoff = async () => {
    if (!handoff) return;
    setHandoffProbing(true);
    try {
      const res = await bridgeRequest<{ ok?: boolean; data?: ProbeResult; error?: string }>(
        'downloader.probe',
        {
          url: handoff.url,
          referer: handoff.referer,
          cookies: handoff.cookies,
          userAgent: handoff.userAgent,
        },
        { silent: true },
      );
      if (res?.ok && res.data) {
        setHandoff((prev) =>
          prev
            ? {
                ...prev,
                size: res.data?.size ?? prev.size,
                finalUrl: res.data?.finalUrl || prev.finalUrl,
              }
            : prev,
        );
        if (!handoffFileName.trim() && res.data.fileName) {
          setHandoffFileName(res.data.fileName);
        }
      }
    } finally {
      setHandoffProbing(false);
    }
  };

  const handleClearCompleted = async () => {
    await bridgeRequest('downloader.clearCompleted', undefined, { silent: true });
    void refreshState();
  };

  const handleConfirmRemove = async () => {
    if (!removeTarget) return;
    await bridgeRequest(
      'downloader.remove',
      { id: removeTarget.id, deleteFile: removeDeleteFile },
      { silent: true },
    );
    if (detailTaskId === removeTarget.id) {
      setDetailTaskId(null);
    }
    setRemoveTarget(null);
    setRemoveDeleteFile(false);
    void refreshState();
  };

  const handleSubmitRefreshUrl = async () => {
    if (!refreshTarget) return;
    const trimmed = refreshUrlInput.trim();
    if (!trimmed) {
      setRefreshError(t('downloader.urlRequired', 'Please enter a valid HTTP/HTTPS/FTP URL'));
      return;
    }
    const res = await bridgeRequest<{ ok?: boolean; error?: string }>(
      'downloader.refreshUrl',
      { id: refreshTarget.id, url: trimmed, autoResume: true },
      { silent: true },
    );
    if (res && res.ok === false) {
      setRefreshError(res.error || t('downloader.refreshUrlFailed', 'Failed to refresh URL'));
      return;
    }
    setRefreshTarget(null);
    setRefreshUrlInput('');
    setRefreshError(null);
    void refreshState();
  };

  const handleOpenDetails = (task: DownloadTaskRecord) => {
    setDetailTaskId(task.id);
    setChecksumData(null);
    setChecksumError(null);
    setExpectedHash('');
    setCopiedKey(null);
  };

  const handleComputeChecksum = async (id: number) => {
    setChecksumLoading(true);
    setChecksumError(null);
    try {
      const res = await bridgeRequest<{ ok?: boolean; data?: ChecksumResult; error?: string }>(
        'downloader.computeChecksum',
        { id },
        { silent: true },
      );
      if (res?.ok && res.data) {
        setChecksumData(res.data);
      } else {
        setChecksumError(res?.error || t('downloader.checksumFailed', 'Failed to compute checksum'));
      }
    } finally {
      setChecksumLoading(false);
    }
  };

  const handleCopyText = (key: string, value: string) => {
    void navigator.clipboard?.writeText(value);
    setCopiedKey(key);
    window.setTimeout(() => setCopiedKey((prev) => (prev === key ? null : prev)), 1600);
  };

  const handleSubmitAdd = async () => {
    const trimmed = addUrl.trim();
    if (!trimmed) {
      setAddError(t('downloader.urlRequired', 'Please enter a valid HTTP/HTTPS/FTP URL'));
      return;
    }
    const res = await bridgeRequest<{ ok?: boolean; error?: string }>(
      'downloader.add',
      {
        url: trimmed,
        fileName: addFileName.trim() || undefined,
        saveDir: addSaveDir.trim() || undefined,
        maxConnections: addConnections,
        startImmediately: true,
        categoryId: addCategoryId || undefined,
        rememberDir: addDirTouched,
      },
      { silent: true },
    );
    if (res && res.ok === false) {
      setAddError(res.error || t('downloader.addFailed', 'Failed to add download'));
      return;
    }
    setShowAddModal(false);
    void refreshState();
  };

  const handleConfirmHandoff = async (startImmediately: boolean) => {
    if (!handoff) return;
    await bridgeRequest(
      'downloader.confirmHandoff',
      {
        handoffId: handoff.handoffId,
        fileName: handoffFileName.trim() || handoff.fileName,
        saveDir: handoffSaveDir.trim() || handoff.saveDir,
        maxConnections: handoffConnections,
        startImmediately,
        categoryId: handoffCategoryId || undefined,
      },
      { silent: true },
    );
    setHandoff(null);
    void refreshState();
  };

  const handleDismissHandoff = async () => {
    if (!handoff) return;
    await bridgeRequest(
      'downloader.dismissHandoff',
      { handoffId: handoff.handoffId },
      { silent: true },
    );
    setHandoff(null);
  };

  const handleShowPathInFolder = useCallback(
    async (filePath: string) => {
      const res = await bridgeRequest<{
        ok?: boolean;
        error?: string;
        fallbackToParent?: boolean;
      }>('downloader.showInFolder', { path: filePath }, { silent: true });
      if (res?.ok === false) {
        setTrackNotice({
          tone: 'err',
          text:
            res.error === 'file not found'
              ? t('downloader.fileMissing', 'File no longer exists or has been moved')
              : t('downloader.openFolderFailed', 'Failed to open folder'),
        });
        return;
      }
      if (res?.fallbackToParent) {
        setTrackNotice({
          tone: 'ok',
          text: t(
            'downloader.fileMissingOpenedFolder',
            'File was moved or deleted; opened its save folder instead',
          ),
        });
      }
    },
    [t],
  );

  const handleTaskAction = async (
    task: DownloadTaskRecord,
    action: 'pause' | 'resume' | 'open' | 'folder' | 'remove',
  ) => {
    if (action === 'pause') {
      await bridgeRequest('downloader.pause', { id: task.id }, { silent: true });
    } else if (action === 'resume') {
      await bridgeRequest('downloader.resume', { id: task.id }, { silent: true });
    } else if (action === 'open') {
      const res = await bridgeRequest<{ ok?: boolean; error?: string }>(
        'downloader.openFile',
        { path: task.savePath },
        { silent: true },
      );
      if (res?.ok === false) {
        setTrackNotice({
          tone: 'err',
          text:
            res.error === 'file not found'
              ? t('downloader.fileMissing', 'File no longer exists or has been moved')
              : t('downloader.openFileFailed', 'Failed to open file'),
        });
      }
      return;
    } else if (action === 'folder') {
      await handleShowPathInFolder(task.savePath);
      return;
    } else if (action === 'remove') {
      setRemoveTarget(task);
      setRemoveDeleteFile(task.status !== 'completed');
      return;
    }
    void refreshState();
  };

  const handleTrackAndInstall = useCallback(
    async (target: {
      id: number;
      fileName: string;
      savePath: string;
      url: string;
      finalUrl?: string;
      pageUrl?: string;
      sourceBrowser?: string;
    }) => {
      if (!uninstallerEnabled) {
        setTrackNotice({
          tone: 'err',
          text: t('downloader.trackAndInstallDisabled', 'App Uninstaller module is disabled'),
        });
        return;
      }
      if (isMonitorBusy) {
        setTrackNotice({
          tone: 'err',
          text: t('downloader.trackAndInstallBusy', 'Another install trace session is already running'),
        });
        return;
      }
      setStartingTrack(true);
      try {
        const res = await bridgeRequest<{
          started?: boolean;
          error?: string;
          state?: { status?: string };
        }>(
          'appUninstaller.pickInstallerAndMonitor',
          {
            installerPath: target.savePath,
            source: {
              sourceType: 'downloader',
              sourceUrl: target.finalUrl || target.url,
              sourcePageUrl: target.pageUrl || '',
              sourceBrowser: target.sourceBrowser || '',
              downloadTaskId: target.id,
            },
          },
          { silent: true },
        );
        if (res?.state?.status) {
          setMonitorStatus(res.state.status);
        }
        if (res?.started) {
          setCompletedInstallerPrompt((prev) => (prev && prev.id === target.id ? null : prev));
          setJustCompletedTaskId((prev) => (prev === target.id ? null : prev));
          setTrackNotice({
            tone: 'ok',
            text: t('downloader.trackStarted', 'Install tracing started for {{name}}', {
              name: target.fileName,
            }),
          });
          await bridgeRequest('appUninstaller.openWindow', undefined, { silent: true });
        } else {
          setTrackNotice({
            tone: 'err',
            text: t('downloader.trackFailed', 'Failed to start install trace: {{error}}', {
              error: res?.error || 'unknown error',
            }),
          });
        }
      } finally {
        setStartingTrack(false);
      }
    },
    [isMonitorBusy, t, uninstallerEnabled],
  );

  const handlePauseAll = async () => {
    await Promise.all(
      pausableTasks.map((task) =>
        bridgeRequest('downloader.pause', { id: task.id }, { silent: true }),
      ),
    );
    void refreshState();
  };

  const handleResumeAll = async () => {
    await Promise.all(
      pausedTasks.map((task) =>
        bridgeRequest('downloader.resume', { id: task.id }, { silent: true }),
      ),
    );
    void refreshState();
  };

  useEffect(() => {
    if (!showSortMenu) return;
    const onPointerDown = (e: MouseEvent) => {
      if (sortWrapRef.current && !sortWrapRef.current.contains(e.target as Node)) {
        setShowSortMenu(false);
      }
    };
    window.addEventListener('mousedown', onPointerDown);
    return () => window.removeEventListener('mousedown', onPointerDown);
  }, [showSortMenu]);

  useEffect(() => {
    const onKeyDown = (e: KeyboardEvent) => {
      if ((e.ctrlKey || e.metaKey) && e.key.toLowerCase() === 'f') {
        e.preventDefault();
        searchInputRef.current?.focus();
        searchInputRef.current?.select();
        return;
      }
      if ((e.ctrlKey || e.metaKey) && e.key.toLowerCase() === 'n') {
        if (!detailTaskId && !refreshTarget && !removeTarget && !showAddModal && !handoff) {
          e.preventDefault();
          handleOpenAddModal();
        }
        return;
      }
      if (e.key !== 'Escape') return;
      if (showSortMenu) {
        setShowSortMenu(false);
      } else if (detailTaskId !== null) {
        setDetailTaskId(null);
      } else if (refreshTarget) {
        setRefreshTarget(null);
      } else if (removeTarget) {
        setRemoveTarget(null);
      } else if (showAddModal) {
        setShowAddModal(false);
      } else if (document.activeElement === searchInputRef.current && searchQuery) {
        setSearchQuery('');
      }
    };
    window.addEventListener('keydown', onKeyDown);
    return () => window.removeEventListener('keydown', onKeyDown);
    // eslint-disable-next-line react-hooks/exhaustive-deps
  }, [showSortMenu, detailTaskId, refreshTarget, removeTarget, showAddModal, handoff, searchQuery]);

  const sortOptions: { value: SortMode; label: string }[] = useMemo(
    () => [
      { value: 'newest', label: t('downloader.sortNewest', 'Newest') },
      { value: 'oldest', label: t('downloader.sortOldest', 'Oldest') },
      { value: 'sizeDesc', label: t('downloader.sortSizeDesc', 'Largest') },
      { value: 'nameAsc', label: t('downloader.sortNameAsc', 'Name (A-Z)') },
    ],
    [t],
  );

  const currentSortLabel =
    sortOptions.find((opt) => opt.value === sortMode)?.label ?? sortOptions[0].label;

  const handleSelectFilterTab = (tab: FilterTab) => {
    setFilter(tab);
    if (tab === 'all') {
      setCategoryFilter('all');
    }
  };

  const activeCategoryLabel = useMemo(() => {
    if (categoryFilter === 'all') return '';
    return categoryFilter === 'other'
      ? t('downloader.categoryOther', 'Other')
      : resolveCategoryLabel(categoryFilter, categoryFilter);
  }, [categoryFilter, resolveCategoryLabel, t]);

  const formatSourceBrowserLabel = useCallback(
    (source?: string) => {
      if (!source) return '';
      if (source.trim().toLowerCase() === 'browser') {
        return t('downloader.sourceBrowserGeneric', 'Browser');
      }
      return source;
    },
    [t],
  );

  return (
    <div className="dl-shell">
      {/* 顶栏 */}
      <header
        className="dl-titlebar"
        onMouseDown={(e) => {
          if ((e.target as HTMLElement).closest('button, input')) return;
          void bridgeRequest('downloader.dragMove', undefined, { silent: true });
        }}
        onDoubleClick={(e) => {
          if ((e.target as HTMLElement).closest('button, input')) return;
          void bridgeRequest('downloader.toggleMaximizeWindow', undefined, { silent: true });
        }}
      >
        <div className="dl-titlebar-left">
          <Download size={17} />
          <span className="dl-titlebar-name">
            {t('downloader.windowTitle', 'FuyuKit Download Manager')}
          </span>
          <span
            className={`dl-speed-indicator ${(state?.totalSpeedBps ?? 0) > 0 ? 'is-active' : ''} ${globalLimitKbps > 0 ? 'is-limited' : ''}`}
          >
            <Gauge size={13} />
            <span>{formatSpeed(state?.totalSpeedBps ?? 0)}</span>
            {globalLimitKbps > 0 && (
              <>
                <span className="dl-meta-sep" aria-hidden="true">&middot;</span>
                <span className="dl-speed-cap">
                  {t('downloader.speedLimitActive', 'Limit {{speed}}', {
                    speed: formatSpeed(globalLimitKbps * 1024),
                  })}
                </span>
              </>
            )}
          </span>
        </div>

        <div className="dl-titlebar-actions">
          {pausableTasks.length > 0 && (
            <button
              type="button"
              className="dl-toolbar-icon-btn"
              title={t('downloader.pauseAll', 'Pause All')}
              aria-label={t('downloader.pauseAll', 'Pause All')}
              onClick={() => void handlePauseAll()}
            >
              <Pause size={14} />
              <span>{t('downloader.pauseAll', 'Pause All')}</span>
            </button>
          )}
          {pausedTasks.length > 0 && (
            <button
              type="button"
              className="dl-toolbar-icon-btn"
              title={t('downloader.resumeAll', 'Resume All')}
              aria-label={t('downloader.resumeAll', 'Resume All')}
              onClick={() => void handleResumeAll()}
            >
              <Play size={14} />
              <span>{t('downloader.resumeAll', 'Resume All')}</span>
            </button>
          )}
          <button type="button" className="dl-primary-btn" onClick={handleOpenAddModal}>
            <Plus size={15} />
            <span>{t('downloader.newDownload', 'New Download')}</span>
          </button>
          <span className="dl-titlebar-divider" aria-hidden="true" />
          <div className="dl-win-controls">
            <button
              type="button"
              className="dl-win-btn"
              title={t('downloader.minimizeWindow', 'Minimize')}
              aria-label={t('downloader.minimizeWindow', 'Minimize')}
              onClick={() => void bridgeRequest('downloader.minimizeWindow', undefined, { silent: true })}
            >
              <Minus size={13} strokeWidth={1.8} />
            </button>
            <button
              type="button"
              className="dl-win-btn"
              title={
                isMaximized
                  ? t('window.restore', 'Restore')
                  : t('downloader.maximizeWindow', 'Maximize')
              }
              aria-label={
                isMaximized
                  ? t('window.restore', 'Restore')
                  : t('downloader.maximizeWindow', 'Maximize')
              }
              onClick={() =>
                void bridgeRequest('downloader.toggleMaximizeWindow', undefined, { silent: true })
              }
            >
              {isMaximized ? (
                <Copy size={11} strokeWidth={1.8} style={{ transform: 'rotate(90deg)' }} />
              ) : (
                <Square size={11} strokeWidth={1.8} />
              )}
            </button>
            <button
              type="button"
              className="dl-win-btn dl-win-close"
              title={t('downloader.closeWindow', 'Close')}
              aria-label={t('downloader.closeWindow', 'Close')}
              onClick={() => void bridgeRequest('downloader.closeWindow', undefined, { silent: true })}
            >
              <X size={13} strokeWidth={1.8} />
            </button>
          </div>
        </div>
      </header>

      {/* 主体：左侧状态导航 + 右侧搜索/分类筛选与任务列表 */}
      <div className="dl-body">
        <aside className="dl-sidebar">
          {(
            [
              ['all', t('downloader.filter_all', 'All Downloads'), statusCounts.all],
              ['active', t('downloader.filter_active', 'Active'), statusCounts.active],
              ['completed', t('downloader.filter_completed', 'Completed'), statusCounts.completed],
              ['failed', t('downloader.filter_failed', 'Failed'), statusCounts.failed],
            ] as const
          ).map(([tab, label, count]) => (
            <button
              key={tab}
              type="button"
              className={`dl-nav-item ${filter === tab ? 'is-active' : ''}`}
              onClick={() => handleSelectFilterTab(tab)}
            >
              <span className="dl-nav-label">{label}</span>
              <span
                className={`dl-nav-count ${count === 0 ? 'is-zero' : ''} ${tab === 'failed' && count > 0 ? 'is-danger' : ''}`}
              >
                {count}
              </span>
            </button>
          ))}

          <div className="dl-sidebar-spacer" />

          {browserStatus && (
            <button
              type="button"
              className="dl-browser-status"
              title={
                browserStatus.seenBrowsers.length > 0
                  ? browserStatus.seenBrowsers.map((b) => b.name).join(', ')
                  : t('downloader.refreshStatus', 'Refresh')
              }
              onClick={() => void loadBrowserStatus()}
            >
              <span
                className={`dl-browser-dot ${
                  browserStatus.extensionConnected
                    ? 'is-ok'
                    : browserStatus.registered
                      ? 'is-ready'
                      : 'is-off'
                }`}
              />
              <span className="dl-browser-text">
                {browserStatus.extensionConnected
                  ? t('downloader.browserConnected', 'Extension connected')
                  : browserStatus.registered
                    ? t('downloader.browserReady', 'Takeover ready')
                    : t('downloader.browserOffline', 'Takeover not registered')}
              </span>
            </button>
          )}
        </aside>

        <main className="dl-main">
          {(state?.tasks.length ?? 0) > 0 && (
            <>
              <div className="dl-list-toolbar">
                <div className="dl-search-box">
                  <Search size={14} className="dl-search-icon" />
                  <input
                    ref={searchInputRef}
                    type="text"
                    className="dl-search-input"
                    placeholder={t('downloader.searchPlaceholder', 'Search files or hosts...')}
                    value={searchQuery}
                    onChange={(e) => setSearchQuery(e.target.value)}
                  />
                  {searchQuery && (
                    <button
                      type="button"
                      className="dl-search-clear"
                      aria-label={t('downloader.clearSearch', 'Clear search')}
                      onClick={() => {
                        setSearchQuery('');
                        searchInputRef.current?.focus();
                      }}
                    >
                      <X size={13} />
                    </button>
                  )}
                </div>

                <div className="dl-sort-wrap" ref={sortWrapRef}>
                  <button
                    type="button"
                    className={`dl-sort-trigger ${showSortMenu ? 'is-open' : ''}`}
                    aria-haspopup="listbox"
                    aria-expanded={showSortMenu}
                    onClick={() => setShowSortMenu((prev) => !prev)}
                  >
                    <ArrowUpDown size={13} className="dl-sort-icon" />
                    <span className="dl-sort-label">{currentSortLabel}</span>
                    <ChevronDown size={14} className="dl-sort-chevron" />
                  </button>
                  {showSortMenu && (
                    <div className="dl-sort-menu" role="listbox" aria-label={currentSortLabel}>
                      {sortOptions.map((opt) => {
                        const active = opt.value === sortMode;
                        return (
                          <button
                            key={opt.value}
                            type="button"
                            role="option"
                            aria-selected={active}
                            className={`dl-sort-option ${active ? 'is-active' : ''}`}
                            onClick={() => {
                              setSortMode(opt.value);
                              setShowSortMenu(false);
                            }}
                          >
                            <span>{opt.label}</span>
                            {active && <Check size={14} className="dl-sort-check" />}
                          </button>
                        );
                      })}
                    </div>
                  )}
                </div>
              </div>

              <div
                className="dl-category-bar"
                role="tablist"
                aria-label={t('downloader.categoryLabel', 'Category')}
              >
                <button
                  type="button"
                  role="tab"
                  aria-selected={categoryFilter === 'all'}
                  className={`dl-cat-pill ${categoryFilter === 'all' ? 'is-active' : ''}`}
                  onClick={() => setCategoryFilter('all')}
                >
                  <LayoutGrid size={13} />
                  <span>{t('downloader.allTypes', 'All Types')}</span>
                  <span
                    className={`dl-cat-pill-count ${statusScopedTasks.length === 0 ? 'is-zero' : ''}`}
                  >
                    {statusScopedTasks.length}
                  </span>
                </button>

                {categoryItems.map((item) => {
                  const label =
                    item.id === 'other'
                      ? t('downloader.categoryOther', 'Other')
                      : resolveCategoryLabel(item.id, item.id);
                  const active = categoryFilter === item.id;
                  return (
                    <button
                      key={item.id}
                      type="button"
                      role="tab"
                      aria-selected={active}
                      className={`dl-cat-pill is-${item.id} ${active ? 'is-active' : ''} ${item.count === 0 ? 'is-empty' : ''}`}
                      onClick={() => setCategoryFilter((prev) => (prev === item.id ? 'all' : item.id))}
                    >
                      {renderFileTypeIcon(item.id, 13)}
                      <span>{label}</span>
                      <span className={`dl-cat-pill-count ${item.count === 0 ? 'is-zero' : ''}`}>
                        {item.count}
                      </span>
                    </button>
                  );
                })}

                {(state?.completedCount ?? 0) > 0 && (filter === 'all' || filter === 'completed') && (
                  <button
                    type="button"
                    className="dl-clear-completed-btn"
                    onClick={() => void handleClearCompleted()}
                  >
                    <Trash2 size={13} />
                    <span>{t('downloader.clearCompleted', 'Clear Completed')}</span>
                  </button>
                )}
              </div>
            </>
          )}

          {completedInstallerPrompt && uninstallerEnabled && (
            <div className="dl-track-banner" role="status">
              <div className="dl-track-banner-info">
                <Radar size={16} className="dl-track-banner-icon" />
                <div className="dl-track-banner-text">
                  <div className="dl-track-banner-title">
                    {t('downloader.trackPromptTitle', 'Installer ready: {{name}}', {
                      name: completedInstallerPrompt.fileName,
                    })}
                    {extractSourceHost(completedInstallerPrompt.pageUrl || completedInstallerPrompt.finalUrl || completedInstallerPrompt.url) && (
                      <span className="dl-track-banner-domain">
                        {t('downloader.trackPromptFrom', 'From: {{domain}}', {
                          domain: extractSourceHost(
                            completedInstallerPrompt.pageUrl ||
                              completedInstallerPrompt.finalUrl ||
                              completedInstallerPrompt.url,
                          ),
                        })}
                      </span>
                    )}
                  </div>
                  <div className="dl-track-banner-desc">
                    {t(
                      'downloader.trackPromptDesc',
                      'Trace installer changes with App Uninstaller for cleaner removal later',
                    )}
                  </div>
                </div>
              </div>
              <div className="dl-track-banner-actions">
                <button
                  type="button"
                  className="dl-primary-btn"
                  disabled={startingTrack || isMonitorBusy}
                  title={
                    isMonitorBusy
                      ? t('downloader.trackAndInstallBusy', 'Another install trace session is already running')
                      : undefined
                  }
                  onClick={() => void handleTrackAndInstall(completedInstallerPrompt)}
                >
                  <Radar size={14} />
                  <span>{t('downloader.trackAndInstall', 'Track & Install')}</span>
                </button>
                <button
                  type="button"
                  className="dl-icon-btn"
                  title={t('downloader.showInFolder', 'Show in Folder')}
                  aria-label={t('downloader.showInFolder', 'Show in Folder')}
                  onClick={() => void handleShowPathInFolder(completedInstallerPrompt.savePath)}
                >
                  <FolderOpen size={15} />
                </button>
                <button
                  type="button"
                  className="dl-icon-btn"
                  title={t('common.close', 'Close')}
                  aria-label={t('common.close', 'Close')}
                  onClick={() => setCompletedInstallerPrompt(null)}
                >
                  <X size={15} />
                </button>
              </div>
            </div>
          )}

          {trackNotice && (
            <div className={`dl-track-notice ${trackNotice.tone === 'err' ? 'is-err' : 'is-ok'}`} role="status">
              {trackNotice.tone === 'err' ? <AlertTriangle size={14} /> : <CheckCircle2 size={14} />}
              <span>{trackNotice.text}</span>
              <button
                type="button"
                className="dl-track-notice-close"
                aria-label={t('common.close', 'Close')}
                onClick={() => setTrackNotice(null)}
              >
                <X size={13} />
              </button>
            </div>
          )}

          <div className={`dl-scroll-area ${(state?.tasks.length ?? 0) === 0 ? 'is-no-toolbar' : ''}`}>
          {filteredTasks.length === 0 ? (
            <div className="dl-empty">
              {hasActiveFilters && (state?.tasks.length ?? 0) > 0 ? (
                <>
                  <Search size={36} />
                  <div className="dl-empty-title">
                    {categoryFilter !== 'all' && !searchQuery.trim()
                      ? t('downloader.emptyCategoryTitle', 'No {{category}} downloads', {
                          category: activeCategoryLabel,
                        })
                      : t('downloader.noFilterMatchTitle', 'No matching downloads')}
                  </div>
                  <div className="dl-empty-desc">
                    {t(
                      'downloader.noFilterMatchDesc',
                      'Try clearing your search or switching category filters.',
                    )}
                  </div>
                  <button
                    type="button"
                    className="dl-secondary-btn"
                    onClick={() => {
                      setFilter('all');
                      setCategoryFilter('all');
                      setSearchQuery('');
                    }}
                  >
                    <span>{t('downloader.resetFilters', 'Reset Filters')}</span>
                  </button>
                </>
              ) : (
                <>
                  <Download size={36} />
                  <div className="dl-empty-title">
                    {t('downloader.emptyTitle', 'No downloads yet')}
                  </div>
                  <div className="dl-empty-desc">
                    {t(
                      'downloader.emptyDesc',
                      'Click New Download or trigger any download in Chrome / Edge / Firefox with browser takeover enabled.',
                    )}
                  </div>
                </>
              )}
            </div>
          ) : (
            <div className="dl-list">
              {filteredTasks.map((task) => {
                const pct = calcProgressPercent(task);
                const isCompleted = task.status === 'completed';
                const isRunning =
                  task.status === 'downloading' ||
                  task.status === 'probing' ||
                  task.status === 'verifying' ||
                  task.status === 'queued';
                const fileKind = inferFileIconKind(task);
                const host = extractSourceHost(task.finalUrl || task.url);
                const timeInfo = formatTaskTime(
                  task.completedAtMs || task.createdAtMs,
                  (time) => t('downloader.timeToday', 'Today {{time}}', { time }),
                  (time) => t('downloader.timeYesterday', 'Yesterday {{time}}', { time }),
                );

                return (
                  <div
                    key={task.id}
                    className={`dl-card ${isCompleted ? 'is-completed' : ''} ${task.status === 'failed' ? 'is-failed' : ''}`}
                    onDoubleClick={(e) => {
                      if (!isCompleted) return;
                      if ((e.target as HTMLElement).closest('button')) return;
                      void handleTaskAction(task, 'open');
                    }}
                  >
                    <div className="dl-card-top">
                      <div className={`dl-file-icon is-${fileKind}`}>
                        {renderFileTypeIcon(fileKind)}
                        {isCompleted && (
                          <span className="dl-file-done-dot" aria-hidden="true">
                            <Check size={9} strokeWidth={2.75} />
                          </span>
                        )}
                      </div>

                      <div className="dl-file-meta">
                        <button
                          type="button"
                          className="dl-file-name-btn"
                          title={task.fileName}
                          onClick={() => handleOpenDetails(task)}
                        >
                          {task.fileName}
                        </button>
                        <div className="dl-file-sub">
                          <span className="dl-num">
                            {isCompleted
                              ? formatBytes(task.size ?? task.downloaded)
                              : (
                                <>
                                  {formatBytes(task.downloaded)} / {formatBytes(task.size)}
                                  {task.size && task.size > 0 ? ` (${pct.toFixed(1)}%)` : ''}
                                </>
                              )}
                          </span>
                          {task.status === 'downloading' && (
                            <>
                              <span className="dl-meta-sep" aria-hidden="true">&middot;</span>
                              <span className="dl-num dl-meta-speed">{formatSpeed(task.speedBps)}</span>
                              <span className="dl-meta-sep" aria-hidden="true">&middot;</span>
                              <span className="dl-num">
                                {t('downloader.etaLabel', 'ETA {{time}}', {
                                  time: formatEta(task.etaSecs),
                                })}
                              </span>
                              <span className="dl-meta-sep" aria-hidden="true">&middot;</span>
                              <span className="dl-num">
                                {t('downloader.connectionsShort', '{{active}}/{{max}} conn', {
                                  active: task.activeConnections,
                                  max: task.maxConnections,
                                })}
                              </span>
                            </>
                          )}
                          {host && (
                            <>
                              <span className="dl-meta-sep" aria-hidden="true">&middot;</span>
                              <span className="dl-meta-host" title={task.finalUrl || task.url}>
                                {host}
                              </span>
                            </>
                          )}
                          {task.status === 'paused' && (
                            <span className="dl-badge is-warn">
                              <Pause size={11} />
                              {t('downloader.statusPaused', 'Paused')}
                            </span>
                          )}
                          {task.status === 'queued' && (
                            <span className="dl-badge">
                              <Clock size={11} />
                              {t('downloader.statusQueued', 'Queued')}
                            </span>
                          )}
                          {task.status === 'probing' && (
                            <span className="dl-badge is-info">
                              {t('downloader.statusProbing', 'Probing')}
                            </span>
                          )}
                          {task.status === 'verifying' && (
                            <span className="dl-badge is-info">
                              {t('downloader.statusVerifying', 'Verifying')}
                            </span>
                          )}
                          {task.status === 'failed' && (
                            <span className="dl-badge is-err" title={task.error || ''}>
                              <AlertTriangle size={12} />
                              {task.error || t('downloader.statusFailed', 'Failed')}
                            </span>
                          )}
                        </div>
                      </div>

                      {timeInfo && (
                        <span className="dl-card-time" title={timeInfo.full}>
                          {timeInfo.short}
                        </span>
                      )}

                      <div className="dl-card-actions">
                        <div className="dl-card-actions-secondary">
                          <button
                            type="button"
                            className="dl-icon-btn dl-icon-btn--danger"
                            title={t('downloader.remove', 'Remove from list')}
                            aria-label={t('downloader.remove', 'Remove from list')}
                            onClick={() => void handleTaskAction(task, 'remove')}
                          >
                            <Trash2 size={15} />
                          </button>

                          <span className="dl-action-divider" aria-hidden="true" />

                          <button
                            type="button"
                            className="dl-icon-btn"
                            title={t('downloader.taskDetails', 'Task Details & Checksum')}
                            aria-label={t('downloader.taskDetails', 'Task Details & Checksum')}
                            onClick={() => handleOpenDetails(task)}
                          >
                            <Info size={15} />
                          </button>

                          {(task.status === 'failed' || task.status === 'paused') && (
                            <button
                              type="button"
                              className="dl-icon-btn"
                              title={t('downloader.refreshUrl', 'Refresh Download URL')}
                              aria-label={t('downloader.refreshUrl', 'Refresh Download URL')}
                              onClick={() => {
                                setRefreshTarget(task);
                                setRefreshUrlInput(task.url);
                                setRefreshError(null);
                              }}
                            >
                              <Link2 size={15} />
                            </button>
                          )}

                          {isCompleted ? (
                            <>
                              {isTrackableInstallerFile(task.fileName || task.savePath) &&
                                !(uninstallerEnabled && justCompletedTaskId === task.id) && (
                                  <button
                                    type="button"
                                    className="dl-track-pill"
                                    disabled={startingTrack || !uninstallerEnabled || isMonitorBusy}
                                    title={
                                      !uninstallerEnabled
                                        ? t('downloader.trackAndInstallDisabled', 'App Uninstaller module is disabled')
                                        : isMonitorBusy
                                          ? t('downloader.trackAndInstallBusy', 'Another install trace session is already running')
                                          : t('downloader.trackAndInstall', 'Track & Install')
                                    }
                                    aria-label={t('downloader.trackAndInstall', 'Track & Install')}
                                    onClick={() => void handleTrackAndInstall(task)}
                                  >
                                    <Radar size={13} />
                                    <span>{t('downloader.trackInstallShort', 'Track Install')}</span>
                                  </button>
                                )}
                              <button
                                type="button"
                                className="dl-icon-btn"
                                title={t('downloader.openFile', 'Open File')}
                                aria-label={t('downloader.openFile', 'Open File')}
                                onClick={() => void handleTaskAction(task, 'open')}
                              >
                                <ExternalLink size={15} />
                              </button>
                            </>
                          ) : (
                            <button
                              type="button"
                              className="dl-icon-btn"
                              title={t('downloader.showInFolder', 'Show in Folder')}
                              aria-label={t('downloader.showInFolder', 'Show in Folder')}
                              onClick={() => void handleTaskAction(task, 'folder')}
                            >
                              <FolderOpen size={15} />
                            </button>
                          )}
                        </div>

                        {isCompleted &&
                          uninstallerEnabled &&
                          justCompletedTaskId === task.id &&
                          isTrackableInstallerFile(task.fileName || task.savePath) && (
                            <button
                              type="button"
                              className="dl-track-pill is-recent"
                              disabled={startingTrack || isMonitorBusy}
                              title={
                                isMonitorBusy
                                  ? t('downloader.trackAndInstallBusy', 'Another install trace session is already running')
                                  : t('downloader.trackAndInstall', 'Track & Install')
                              }
                              aria-label={t('downloader.trackAndInstall', 'Track & Install')}
                              onClick={() => void handleTrackAndInstall(task)}
                            >
                              <Radar size={13} />
                              <span>{t('downloader.trackInstallShort', 'Track Install')}</span>
                            </button>
                          )}

                        {isRunning ? (
                          <button
                            type="button"
                            className="dl-icon-btn dl-icon-btn--always"
                            title={t('downloader.pause', 'Pause')}
                            aria-label={t('downloader.pause', 'Pause')}
                            onClick={() => void handleTaskAction(task, 'pause')}
                          >
                            <Pause size={15} />
                          </button>
                        ) : !isCompleted ? (
                          <button
                            type="button"
                            className="dl-icon-btn dl-icon-btn--always"
                            title={t('downloader.resume', 'Resume')}
                            aria-label={t('downloader.resume', 'Resume')}
                            onClick={() => void handleTaskAction(task, 'resume')}
                          >
                            <Play size={15} />
                          </button>
                        ) : (
                          <button
                            type="button"
                            className="dl-icon-btn dl-icon-btn--always"
                            title={t('downloader.showInFolder', 'Show in Folder')}
                            aria-label={t('downloader.showInFolder', 'Show in Folder')}
                            onClick={() => void handleTaskAction(task, 'folder')}
                          >
                            <FolderOpen size={15} />
                          </button>
                        )}
                      </div>
                    </div>

                    {!isCompleted && (
                      task.size && task.size > 0 && task.segments && task.segments.length > 1 ? (
                        <div
                          className="dl-progress-track is-segmented"
                          title={t('downloader.segmentsCountTooltip', '{{count}} segments', {
                            count: task.segments.length,
                          })}
                        >
                          {task.segments.map((seg, idx) => {
                            const total = task.size as number;
                            const leftPct = Math.min(100, (seg.start / total) * 100);
                            const doneBytes = Math.max(0, Math.min(seg.cursor, seg.end) - seg.start);
                            const widthPct = Math.min(100 - leftPct, (doneBytes / total) * 100);
                            return (
                              <span key={`card-seg-${idx}`}>
                                {idx > 0 && (
                                  <span
                                    className="dl-inline-seg-tick"
                                    style={{ left: `${leftPct.toFixed(2)}%` }}
                                  />
                                )}
                                <span
                                  className={`dl-inline-seg-fill is-${task.status}`}
                                  style={{ left: `${leftPct.toFixed(2)}%`, width: `${widthPct.toFixed(2)}%` }}
                                />
                              </span>
                            );
                          })}
                        </div>
                      ) : (
                        <div className="dl-progress-track">
                          <div
                            className={`dl-progress-fill is-${task.status}`}
                            style={{ width: `${pct.toFixed(1)}%` }}
                          />
                        </div>
                      )
                    )}
                  </div>
                );
              })}
            </div>
          )}
          </div>
        </main>
      </div>

      {/* 新建下载弹窗 */}
      {showAddModal && (
        <div className="dl-modal-backdrop" onClick={() => setShowAddModal(false)}>
          <div className="dl-modal" onClick={(e) => e.stopPropagation()}>
            <div className="dl-modal-title">{t('downloader.newDownload', 'New Download')}</div>
            <label className="dl-field">
              <span>{t('downloader.urlLabel', 'Download URL')}</span>
              <div className="dl-field-row">
                <input
                  type="url"
                  autoFocus
                  placeholder="https://example.com/archive.zip"
                  value={addUrl}
                  onChange={(e) => {
                    const nextUrl = e.target.value;
                    setAddUrl(nextUrl);
                    setProbeResult(null);
                    if (!addFileName.trim()) {
                      try {
                        const seg = new URL(nextUrl.trim()).pathname.split('/').pop() || '';
                        if (seg.includes('.')) {
                          void syncAddCategoryByName(decodeURIComponent(seg));
                        }
                      } catch {
                        // ignore partial URL while typing
                      }
                    }
                  }}
                />
                <button
                  type="button"
                  className="dl-secondary-btn"
                  disabled={probing || !addUrl.trim()}
                  onClick={() => void handleProbeAddUrl()}
                >
                  <Search size={14} />
                  <span>
                    {probing
                      ? t('downloader.probing', 'Probing...')
                      : t('downloader.probeUrl', 'Probe')}
                  </span>
                </button>
              </div>
            </label>
            {probeResult && (
              <div className="dl-probe-info">
                <span>
                  {t('downloader.fileSize', 'Size')}: {formatBytes(probeResult.size)}
                </span>
                <span>{probeResult.fileName}</span>
                {probeResult.webPage && (
                  <span className="dl-badge is-err">
                    {t('downloader.probeWebPageHint', 'HTML Page')}
                  </span>
                )}
              </div>
            )}
            <label className="dl-field">
              <span>{t('downloader.fileNameLabel', 'File Name (Optional)')}</span>
              <input
                type="text"
                value={addFileName}
                onChange={(e) => {
                  setAddFileName(e.target.value);
                  if (e.target.value.includes('.')) {
                    void syncAddCategoryByName(e.target.value);
                  }
                }}
              />
            </label>
            {(state?.settings.categories?.length ?? 0) > 0 && (
              <label className="dl-field">
                <span>{t('downloader.categoryLabel', 'Category')}</span>
                <select
                  value={addCategoryId}
                  onChange={(e) => {
                    const cid = e.target.value;
                    setAddCategoryId(cid);
                    setAddSaveDir(resolveCategorySaveDirLocal(cid));
                    setAddDirTouched(false);
                  }}
                >
                  <option value="">{t('downloader.categoryGeneral', 'General (Default Folder)')}</option>
                  {state?.settings.categories.map((c) => (
                    <option key={c.id} value={c.id}>
                      {resolveCategoryLabel(c.id, c.name)}
                    </option>
                  ))}
                </select>
              </label>
            )}
            <label className="dl-field">
              <span>{t('downloader.saveDirLabel', 'Save Folder')}</span>
              <div className="dl-field-row">
                <input
                  type="text"
                  value={addSaveDir}
                  onChange={(e) => {
                    setAddSaveDir(e.target.value);
                    setAddDirTouched(true);
                  }}
                />
                <button
                  type="button"
                  className="dl-secondary-btn"
                  onClick={() => {
                    void bridgeRequest<{ success?: boolean; path?: string }>(
                      'system.browseFileLocksmithTarget',
                      { folder: true },
                      { silent: true },
                    ).then((res) => {
                      if (res?.success && res.path) {
                        setAddSaveDir(res.path);
                        setAddDirTouched(true);
                      }
                    });
                  }}
                >
                  <FolderOpen size={14} />
                  <span>{t('downloader.browseFolder', 'Browse')}</span>
                </button>
              </div>
            </label>
            <label className="dl-field">
              <span>{t('downloader.connectionsLabel', 'Parallel Connections (1-32)')}</span>
              <input
                type="number"
                min={1}
                max={32}
                value={addConnections}
                onChange={(e) =>
                  setAddConnections(Math.max(1, Math.min(32, Number(e.target.value) || 8)))
                }
              />
            </label>
            {addError && <div className="dl-error">{addError}</div>}
            <div className="dl-modal-footer">
              <button type="button" className="dl-secondary-btn" onClick={() => setShowAddModal(false)}>
                {t('common.cancel', 'Cancel')}
              </button>
              <button type="button" className="dl-primary-btn" onClick={() => void handleSubmitAdd()}>
                <Download size={15} />
                <span>{t('downloader.startDownload', 'Start Download')}</span>
              </button>
            </div>
          </div>
        </div>
      )}

      {/* 浏览器接管确认弹窗 (P0) */}
      {handoff && (
        <div className="dl-modal-backdrop">
          <div className="dl-modal">
            <div className="dl-modal-title">
              <Globe size={18} />
              <span>{t('downloader.browserHandoffTitle', 'Browser Download Captured')}</span>
            </div>
            <div className="dl-handoff-url" title={handoff.url}>
              {handoff.url}
            </div>
            <div className="dl-handoff-meta">
              <span>
                {t('downloader.fileSize', 'Size')}: {formatBytes(handoff.size)}
              </span>
              {handoff.mime && <span>{handoff.mime}</span>}
              {!handoff.size && (
                <button
                  type="button"
                  className="dl-secondary-btn"
                  disabled={handoffProbing}
                  onClick={() => void handleProbeHandoff()}
                >
                  <Search size={13} />
                  <span>
                    {handoffProbing
                      ? t('downloader.probing', 'Probing...')
                      : t('downloader.probeUrl', 'Probe')}
                  </span>
                </button>
              )}
            </div>
            <label className="dl-field">
              <span>{t('downloader.fileNameLabel', 'File Name')}</span>
              <input
                type="text"
                value={handoffFileName}
                onChange={(e) => setHandoffFileName(e.target.value)}
              />
            </label>
            {(state?.settings.categories?.length ?? 0) > 0 && (
              <label className="dl-field">
                <span>{t('downloader.categoryLabel', 'Category')}</span>
                <select
                  value={handoffCategoryId}
                  onChange={(e) => {
                    const cid = e.target.value;
                    setHandoffCategoryId(cid);
                    setHandoffSaveDir(resolveCategorySaveDirLocal(cid));
                  }}
                >
                  <option value="">{t('downloader.categoryGeneral', 'General (Default Folder)')}</option>
                  {state?.settings.categories.map((c) => (
                    <option key={c.id} value={c.id}>
                      {resolveCategoryLabel(c.id, c.name)}
                    </option>
                  ))}
                </select>
              </label>
            )}
            <label className="dl-field">
              <span>{t('downloader.saveDirLabel', 'Save Folder')}</span>
              <div className="dl-field-row">
                <input
                  type="text"
                  value={handoffSaveDir}
                  onChange={(e) => setHandoffSaveDir(e.target.value)}
                />
                <button
                  type="button"
                  className="dl-secondary-btn"
                  onClick={() => {
                    void bridgeRequest<{ success?: boolean; path?: string }>(
                      'system.browseFileLocksmithTarget',
                      { folder: true },
                      { silent: true },
                    ).then((res) => {
                      if (res?.success && res.path) {
                        setHandoffSaveDir(res.path);
                      }
                    });
                  }}
                >
                  <FolderOpen size={14} />
                  <span>{t('downloader.browseFolder', 'Browse')}</span>
                </button>
              </div>
            </label>
            <label className="dl-field">
              <span>{t('downloader.connectionsLabel', 'Parallel Connections (1-32)')}</span>
              <input
                type="number"
                min={1}
                max={32}
                value={handoffConnections}
                onChange={(e) =>
                  setHandoffConnections(Math.max(1, Math.min(32, Number(e.target.value) || 8)))
                }
              />
            </label>
            <div className="dl-modal-footer">
              <button type="button" className="dl-secondary-btn" onClick={() => void handleDismissHandoff()}>
                {t('common.cancel', 'Cancel')}
              </button>
              <button
                type="button"
                className="dl-secondary-btn"
                onClick={() => void handleConfirmHandoff(false)}
              >
                {t('downloader.downloadLater', 'Add Paused')}
              </button>
              <button
                type="button"
                className="dl-primary-btn"
                onClick={() => void handleConfirmHandoff(true)}
              >
                <Download size={15} />
                <span>{t('downloader.startDownload', 'Start Download')}</span>
              </button>
            </div>
          </div>
        </div>
      )}

      {/* 删除确认弹窗（可选连带删除磁盘文件） */}
      {removeTarget && (
        <div className="dl-modal-backdrop" onClick={() => setRemoveTarget(null)}>
          <div className="dl-modal" onClick={(e) => e.stopPropagation()}>
            <div className="dl-modal-title">
              <Trash2 size={18} />
              <span>{t('downloader.removeConfirmTitle', 'Remove Download Task')}</span>
            </div>
            <div className="dl-handoff-url" title={removeTarget.fileName}>
              {removeTarget.fileName}
            </div>
            <label className="dl-checkbox-row">
              <input
                type="checkbox"
                checked={removeDeleteFile}
                onChange={(e) => setRemoveDeleteFile(e.target.checked)}
              />
              <span>{t('downloader.deleteDiskFile', 'Also delete local file from disk')}</span>
            </label>
            <div className="dl-modal-footer">
              <button type="button" className="dl-secondary-btn" onClick={() => setRemoveTarget(null)}>
                {t('common.cancel', 'Cancel')}
              </button>
              <button
                type="button"
                className="dl-danger-btn"
                onClick={() => void handleConfirmRemove()}
              >
                <Trash2 size={14} />
                <span>{t('downloader.confirmRemove', 'Remove')}</span>
              </button>
            </div>
          </div>
        </div>
      )}

      {/* 刷新失效链接弹窗 */}
      {refreshTarget && (
        <div className="dl-modal-backdrop" onClick={() => setRefreshTarget(null)}>
          <div className="dl-modal" onClick={(e) => e.stopPropagation()}>
            <div className="dl-modal-title">
              <Link2 size={18} />
              <span>{t('downloader.refreshUrlTitle', 'Refresh Expired Download URL')}</span>
            </div>
            <label className="dl-field">
              <span>{t('downloader.newUrlLabel', 'New Download URL')}</span>
              <input
                type="url"
                autoFocus
                value={refreshUrlInput}
                onChange={(e) => setRefreshUrlInput(e.target.value)}
              />
            </label>
            {refreshError && <div className="dl-error">{refreshError}</div>}
            <div className="dl-modal-footer">
              <button type="button" className="dl-secondary-btn" onClick={() => setRefreshTarget(null)}>
                {t('common.cancel', 'Cancel')}
              </button>
              <button
                type="button"
                className="dl-primary-btn"
                onClick={() => void handleSubmitRefreshUrl()}
              >
                <Play size={14} />
                <span>{t('downloader.refreshAndResume', 'Update & Resume')}</span>
              </button>
            </div>
          </div>
        </div>
      )}

      {/* 任务详情、分段视图、事件日志与文件校验和弹窗 */}
      {detailTask && (
        <div className="dl-modal-backdrop" onClick={() => setDetailTaskId(null)}>
          <div className="dl-modal dl-modal-wide" onClick={(e) => e.stopPropagation()}>
            <div className="dl-modal-title">
              <Info size={18} />
              <span>{detailTask.fileName}</span>
            </div>

            <div className="dl-detail-section">
              <div className="dl-detail-section-title">
                {t('downloader.detailBasic', 'Task Information')}
              </div>
              <div className="dl-detail-kv">
                <span className="dl-detail-k">{t('downloader.urlLabel', 'URL')}</span>
                <span className="dl-detail-v">{detailTask.url}</span>
                <span className="dl-detail-k">{t('downloader.savePathLabel', 'Save Path')}</span>
                <span className="dl-detail-v">{detailTask.savePath}</span>
                <span className="dl-detail-k">{t('downloader.fileSize', 'Size')}</span>
                <span className="dl-detail-v">
                  {formatBytes(detailTask.downloaded)} / {formatBytes(detailTask.size)} (
                  {t('downloader.connectionsShort', '{{active}}/{{max}} conn', {
                    active: detailTask.activeConnections,
                    max: detailTask.maxConnections,
                  })}
                  )
                </span>
                <span className="dl-detail-k">{t('downloader.resumableLabel', 'Resumable')}</span>
                <span className="dl-detail-v">
                  {detailTask.resumable === true
                    ? t('downloader.yes', 'Yes')
                    : detailTask.resumable === false
                      ? t('downloader.no', 'No')
                      : '--'}
                </span>
                {detailTask.sourceBrowser && (
                  <>
                    <span className="dl-detail-k">
                      {t('downloader.sourceBrowserGeneric', 'Browser')}
                    </span>
                    <span className="dl-detail-v">
                      {formatSourceBrowserLabel(detailTask.sourceBrowser)}
                    </span>
                  </>
                )}
                {detailTask.categoryId && (
                  <>
                    <span className="dl-detail-k">
                      {t('downloader.categoryLabel', 'Category')}
                    </span>
                    <span className="dl-detail-v">
                      {resolveCategoryLabel(detailTask.categoryId, detailTask.categoryName)}
                    </span>
                  </>
                )}
              </div>
            </div>

            {detailTask.size && detailTask.size > 0 && (
              <div className="dl-detail-section">
                <div
                  style={{
                    display: 'flex',
                    alignItems: 'center',
                    justifyContent: 'space-between',
                    gap: '8px',
                  }}
                >
                  <span className="dl-detail-section-title">
                    {t('downloader.overallProgress', 'Overall Progress')} (
                    {calcProgressPercent(detailTask).toFixed(1)}%)
                  </span>
                  {detailTask.segments && detailTask.segments.length > 0 && (
                    <span className="dl-detail-k">
                      {t('downloader.segmentsTitle', 'Multi-Segment Progress')} ({detailTask.segments.length})
                    </span>
                  )}
                </div>
                <div className="dl-progress-track">
                  <div
                    className={`dl-progress-fill is-${detailTask.status}`}
                    style={{ width: `${calcProgressPercent(detailTask).toFixed(1)}%` }}
                  />
                </div>
                {detailTask.segments && detailTask.segments.length > 0 && (
                  <>
                    <div className="dl-segment-track">
                      {detailTask.segments.map((seg, idx) => {
                        const total = detailTask.size as number;
                        const leftPct = Math.min(100, (seg.start / total) * 100);
                        const doneBytes = Math.max(0, Math.min(seg.cursor, seg.end) - seg.start);
                        const widthPct = Math.min(100 - leftPct, (doneBytes / total) * 100);
                        const isSegDone = seg.cursor >= seg.end;
                        return (
                          <div key={`detail-seg-wrap-${idx}`}>
                            {idx > 0 && (
                              <div
                                className="dl-segment-start-tick"
                                style={{ left: `${leftPct.toFixed(2)}%` }}
                              />
                            )}
                            <div
                              className={`dl-segment-bar ${isSegDone ? 'is-done' : ''}`}
                              style={{ left: `${leftPct.toFixed(2)}%`, width: `${widthPct.toFixed(2)}%` }}
                            />
                          </div>
                        );
                      })}
                    </div>
                    <div className="dl-segment-table">
                      {detailTask.segments.map((seg, idx) => {
                        const segTotal = Math.max(1, seg.end - seg.start);
                        const segDone = Math.max(0, Math.min(seg.cursor, seg.end) - seg.start);
                        const segPct = Math.min(100, (segDone / segTotal) * 100);
                        return (
                          <div key={`detail-seg-row-${idx}`} className="dl-segment-row">
                            <span className="dl-segment-row-idx">#{idx + 1}</span>
                            <span>
                              {formatBytes(segDone)} / {formatBytes(segTotal)}
                            </span>
                            <span className="dl-segment-row-pct">{segPct.toFixed(1)}%</span>
                          </div>
                        );
                      })}
                    </div>
                  </>
                )}
              </div>
            )}

            <div className="dl-detail-section">
              <div
                style={{
                  display: 'flex',
                  alignItems: 'center',
                  justifyContent: 'space-between',
                  gap: '8px',
                }}
              >
                <span className="dl-detail-section-title">
                  {t('downloader.checksumTitle', 'File Checksum (MD5 / SHA-1 / SHA-256)')}
                </span>
                <button
                  type="button"
                  className="dl-secondary-btn"
                  disabled={checksumLoading || detailTask.status !== 'completed'}
                  onClick={() => void handleComputeChecksum(detailTask.id)}
                >
                  <ShieldCheck size={14} />
                  <span>
                    {checksumLoading
                      ? t('downloader.computingChecksum', 'Computing...')
                      : t('downloader.computeChecksum', 'Compute Checksum')}
                  </span>
                </button>
              </div>
              {checksumError && <div className="dl-error">{checksumError}</div>}
              {checksumData && (
                <>
                  {(
                    [
                      ['MD5', checksumData.md5],
                      ['SHA-1', checksumData.sha1],
                      ['SHA-256', checksumData.sha256],
                    ] as const
                  ).map(([algo, val]) => (
                    <div key={algo} className="dl-hash-row">
                      <span className="dl-hash-algo">{algo}</span>
                      <span className="dl-hash-val">{val}</span>
                      <button
                        type="button"
                        className="dl-icon-btn"
                        title={t('common.copy', 'Copy')}
                        onClick={() => handleCopyText(algo, val)}
                      >
                        {copiedKey === algo ? <CheckCircle2 size={14} /> : <Copy size={14} />}
                      </button>
                    </div>
                  ))}
                  <label className="dl-field">
                    <span>{t('downloader.expectedHashLabel', 'Verify Against Expected Hash')}</span>
                    <input
                      type="text"
                      placeholder={t(
                        'downloader.expectedHashPlaceholder',
                        'Paste MD5 / SHA-1 / SHA-256 hash to compare...',
                      )}
                      value={expectedHash}
                      onChange={(e) => setExpectedHash(e.target.value)}
                    />
                  </label>
                  {expectedHash.trim() && (() => {
                    const norm = expectedHash
                      .trim()
                      .toLowerCase()
                      .replace(/^(md5|sha1|sha-1|sha256|sha-256)[:=\s]+/, '')
                      .split(/\s+/)[0];
                    const matched =
                      norm === checksumData.md5 ||
                      norm === checksumData.sha1 ||
                      norm === checksumData.sha256;
                    return (
                      <div className={`dl-hash-match ${matched ? 'is-ok' : 'is-err'}`}>
                        {matched ? <CheckCircle2 size={15} /> : <AlertTriangle size={15} />}
                        <span>
                          {matched
                            ? t('downloader.hashMatched', 'Checksum matched')
                            : t('downloader.hashMismatch', 'Checksum does not match')}
                        </span>
                      </div>
                    );
                  })()}
                </>
              )}
            </div>

            {detailTask.events && detailTask.events.length > 0 && (
              <div className="dl-detail-section">
                <div className="dl-detail-section-title">
                  {t('downloader.eventLogTitle', 'Event Log')}
                </div>
                <div className="dl-event-log">
                  {detailTask.events.map((ev) => (
                    <div key={ev.seq}>
                      [{new Date(ev.timeMs).toLocaleTimeString()}] {ev.text}
                    </div>
                  ))}
                </div>
              </div>
            )}

            <div className="dl-modal-footer">
              {detailTask.status === 'completed' &&
                isTrackableInstallerFile(detailTask.fileName || detailTask.savePath) && (
                  <button
                    type="button"
                    className="dl-secondary-btn"
                    disabled={startingTrack || !uninstallerEnabled || isMonitorBusy}
                    title={
                      !uninstallerEnabled
                        ? t('downloader.trackAndInstallDisabled', 'App Uninstaller module is disabled')
                        : isMonitorBusy
                          ? t('downloader.trackAndInstallBusy', 'Another install trace session is already running')
                          : undefined
                    }
                    onClick={() => void handleTrackAndInstall(detailTask)}
                  >
                    <Radar size={14} />
                    <span>{t('downloader.trackAndInstall', 'Track & Install')}</span>
                  </button>
                )}
              <button
                type="button"
                className="dl-secondary-btn"
                onClick={() => handleCopyText('url', detailTask.url)}
              >
                <Copy size={14} />
                <span>
                  {copiedKey === 'url'
                    ? t('downloader.copied', 'Copied')
                    : t('downloader.copyUrl', 'Copy URL')}
                </span>
              </button>
              <button type="button" className="dl-primary-btn" onClick={() => setDetailTaskId(null)}>
                {t('common.close', 'Close')}
              </button>
            </div>
          </div>
        </div>
      )}
    </div>
  );
};

export default DownloaderApp;
