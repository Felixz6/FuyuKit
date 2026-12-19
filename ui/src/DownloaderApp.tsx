/* ─────────────────────────────────────────────────────────────────────────────
 * DownloaderApp.tsx — 独立无边框 Apple 液态玻璃下载管理器窗口
 * ───────────────────────────────────────────────────────────────────────────── */

import { useCallback, useEffect, useMemo, useState, type FC } from 'react';
import {
  CheckCircle2,
  Copy,
  Download,
  FolderOpen,
  Globe,
  Info,
  Link2,
  Maximize2,
  Minimize2,
  Minus,
  Pause,
  Play,
  Plus,
  Search,
  ShieldCheck,
  Trash2,
  X,
  ExternalLink,
  AlertTriangle,
} from 'lucide-react';
import { useTranslation } from 'react-i18next';
import { bridgeRequest, useBridgeEvent } from './hooks/useBridge';
import {
  calcProgressPercent,
  formatBytes,
  formatEta,
  formatSpeed,
  type BrowserHandoffPayload,
  type CategoryResolution,
  type ChecksumResult,
  type DownloaderStateSnapshot,
  type DownloadTaskRecord,
  type ProbeResult,
} from './downloader/types';
import './DownloaderApp.css';

type FilterTab = 'all' | 'active' | 'completed' | 'failed';

export const DownloaderApp: FC = () => {
  const { t } = useTranslation();
  const [state, setState] = useState<DownloaderStateSnapshot | null>(null);
  const [filter, setFilter] = useState<FilterTab>('all');
  const [isMaximized, setIsMaximized] = useState(false);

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

  // Remove confirmation modal (with optional delete disk file, checked by default)
  const [removeTarget, setRemoveTarget] = useState<DownloadTaskRecord | null>(null);
  const [removeDeleteFile, setRemoveDeleteFile] = useState(true);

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
    return () => {
      active = false;
    };
  }, []);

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

  const filteredTasks = useMemo(() => {
    const tasks = state?.tasks ?? [];
    if (filter === 'active') {
      return tasks.filter((x) =>
        ['queued', 'probing', 'downloading', 'verifying', 'paused'].includes(x.status),
      );
    }
    if (filter === 'completed') {
      return tasks.filter((x) => x.status === 'completed');
    }
    if (filter === 'failed') {
      return tasks.filter((x) => x.status === 'failed');
    }
    return tasks;
  }, [state, filter]);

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
    setRemoveDeleteFile(true);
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

  const handleTaskAction = async (
    task: DownloadTaskRecord,
    action: 'pause' | 'resume' | 'open' | 'folder' | 'remove',
  ) => {
    if (action === 'pause') {
      await bridgeRequest('downloader.pause', { id: task.id }, { silent: true });
    } else if (action === 'resume') {
      await bridgeRequest('downloader.resume', { id: task.id }, { silent: true });
    } else if (action === 'open') {
      await bridgeRequest('downloader.openFile', { path: task.savePath }, { silent: true });
    } else if (action === 'folder') {
      await bridgeRequest('downloader.showInFolder', { path: task.savePath }, { silent: true });
    } else if (action === 'remove') {
      setRemoveTarget(task);
      setRemoveDeleteFile(true);
      return;
    }
    void refreshState();
  };

  return (
    <div className="dl-shell">
      {/* 顶栏 */}
      <header
        className="dl-titlebar"
        onMouseDown={(e) => {
          if ((e.target as HTMLElement).closest('button')) return;
          void bridgeRequest('downloader.dragMove', undefined, { silent: true });
        }}
        onDoubleClick={(e) => {
          if ((e.target as HTMLElement).closest('button')) return;
          void bridgeRequest('downloader.toggleMaximizeWindow', undefined, { silent: true });
        }}
      >
        <div className="dl-titlebar-left">
          <Download size={17} />
          <span className="dl-titlebar-name">
            {t('downloader.windowTitle', 'FuyuKit Download Manager')}
          </span>
          <span className="dl-speed-pill">
            {formatSpeed(state?.totalSpeedBps ?? 0)}
          </span>
        </div>

        <div className="dl-titlebar-actions">
          <button type="button" className="dl-primary-btn" onClick={handleOpenAddModal}>
            <Plus size={15} />
            <span>{t('downloader.newDownload', 'New Download')}</span>
          </button>
          <button
            type="button"
            className="dl-win-btn"
            aria-label="Minimize"
            onClick={() => void bridgeRequest('downloader.minimizeWindow', undefined, { silent: true })}
          >
            <Minus size={15} />
          </button>
          <button
            type="button"
            className="dl-win-btn"
            aria-label="Maximize"
            onClick={() =>
              void bridgeRequest('downloader.toggleMaximizeWindow', undefined, { silent: true })
            }
          >
            {isMaximized ? <Minimize2 size={14} /> : <Maximize2 size={14} />}
          </button>
          <button
            type="button"
            className="dl-win-btn dl-win-close"
            aria-label="Close"
            onClick={() => void bridgeRequest('downloader.closeWindow', undefined, { silent: true })}
          >
            <X size={15} />
          </button>
        </div>
      </header>

      {/* 主体：左侧筛选 + 右侧任务列表 */}
      <div className="dl-body">
        <aside className="dl-sidebar">
          {(
            [
              ['all', t('downloader.filter_all', 'All Downloads')],
              ['active', t('downloader.filter_active', 'Active')],
              ['completed', t('downloader.filter_completed', 'Completed')],
              ['failed', t('downloader.filter_failed', 'Failed')],
            ] as const
          ).map(([tab, label]) => (
            <button
              key={tab}
              type="button"
              className={`dl-nav-item ${filter === tab ? 'is-active' : ''}`}
              onClick={() => setFilter(tab)}
            >
              <span>{label}</span>
            </button>
          ))}
          <div className="dl-sidebar-spacer" />
          {(state?.completedCount ?? 0) > 0 && (
            <button
              type="button"
              className="dl-sidebar-clear"
              onClick={() => void handleClearCompleted()}
            >
              <Trash2 size={14} />
              <span>{t('downloader.clearCompleted', 'Clear Completed')}</span>
            </button>
          )}
        </aside>

        <main className="dl-main">
          {filteredTasks.length === 0 ? (
            <div className="dl-empty">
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
            </div>
          ) : (
            <div className="dl-list">
              {filteredTasks.map((task) => {
                const pct = calcProgressPercent(task);
                const isRunning =
                  task.status === 'downloading' ||
                  task.status === 'probing' ||
                  task.status === 'verifying' ||
                  task.status === 'queued';

                return (
                  <div key={task.id} className="dl-card">
                    <div className="dl-card-top">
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
                          <span>
                            {formatBytes(task.downloaded)} / {formatBytes(task.size)}
                            {task.size && task.size > 0 ? ` (${pct.toFixed(1)}%)` : ''}
                          </span>
                          {isRunning && (
                            <>
                              <span>{formatSpeed(task.speedBps)}</span>
                              <span>ETA {formatEta(task.etaSecs)}</span>
                              <span>
                                {task.activeConnections}/{task.maxConnections} conn
                              </span>
                            </>
                          )}
                          {task.sourceBrowser && (
                            <span className="dl-badge">
                              <Globe size={12} />
                              {task.sourceBrowser}
                            </span>
                          )}
                          {task.categoryId && (
                            <span className="dl-badge">
                              {resolveCategoryLabel(task.categoryId, task.categoryName)}
                            </span>
                          )}
                          {task.status === 'completed' && (
                            <span className="dl-badge is-ok">
                              <CheckCircle2 size={12} />
                              {t('downloader.statusCompleted', 'Completed')}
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

                      <div className="dl-card-actions">
                        {isRunning ? (
                          <button
                            type="button"
                            className="dl-icon-btn"
                            title={t('downloader.pause', 'Pause')}
                            onClick={() => void handleTaskAction(task, 'pause')}
                          >
                            <Pause size={15} />
                          </button>
                        ) : task.status !== 'completed' ? (
                          <button
                            type="button"
                            className="dl-icon-btn"
                            title={t('downloader.resume', 'Resume')}
                            onClick={() => void handleTaskAction(task, 'resume')}
                          >
                            <Play size={15} />
                          </button>
                        ) : (
                          <button
                            type="button"
                            className="dl-icon-btn"
                            title={t('downloader.openFile', 'Open File')}
                            onClick={() => void handleTaskAction(task, 'open')}
                          >
                            <ExternalLink size={15} />
                          </button>
                        )}

                        {(task.status === 'failed' || task.status === 'paused') && (
                          <button
                            type="button"
                            className="dl-icon-btn"
                            title={t('downloader.refreshUrl', 'Refresh Download URL')}
                            onClick={() => {
                              setRefreshTarget(task);
                              setRefreshUrlInput(task.url);
                              setRefreshError(null);
                            }}
                          >
                            <Link2 size={15} />
                          </button>
                        )}
                        <button
                          type="button"
                          className="dl-icon-btn"
                          title={t('downloader.taskDetails', 'Task Details & Checksum')}
                          onClick={() => handleOpenDetails(task)}
                        >
                          <Info size={15} />
                        </button>
                        <button
                          type="button"
                          className="dl-icon-btn"
                          title={t('downloader.showInFolder', 'Show in Folder')}
                          onClick={() => void handleTaskAction(task, 'folder')}
                        >
                          <FolderOpen size={15} />
                        </button>
                        <button
                          type="button"
                          className="dl-icon-btn"
                          title={t('downloader.remove', 'Remove from list')}
                          onClick={() => void handleTaskAction(task, 'remove')}
                        >
                          <Trash2 size={15} />
                        </button>
                      </div>
                    </div>

                    <div className="dl-progress-track">
                      <div
                        className={`dl-progress-fill is-${task.status}`}
                        style={{ width: `${pct.toFixed(1)}%` }}
                      />
                    </div>
                  </div>
                );
              })}
            </div>
          )}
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
                  {detailTask.activeConnections}/{detailTask.maxConnections} conn)
                </span>
                <span className="dl-detail-k">{t('downloader.resumableLabel', 'Resumable')}</span>
                <span className="dl-detail-v">
                  {detailTask.resumable === true
                    ? t('downloader.yes', 'Yes')
                    : detailTask.resumable === false
                      ? t('downloader.no', 'No')
                      : '--'}
                </span>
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
