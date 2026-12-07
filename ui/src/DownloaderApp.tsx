/* ─────────────────────────────────────────────────────────────────────────────
 * DownloaderApp.tsx — 独立无边框 Apple 液态玻璃下载管理器窗口
 * ───────────────────────────────────────────────────────────────────────────── */

import { useCallback, useEffect, useMemo, useState, type FC } from 'react';
import {
  CheckCircle2,
  Download,
  FolderOpen,
  Globe,
  Maximize2,
  Minimize2,
  Minus,
  Pause,
  Play,
  Plus,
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
  type DownloaderStateSnapshot,
  type DownloadTaskRecord,
} from './downloader/types';
import './DownloaderApp.css';

type FilterTab = 'all' | 'active' | 'completed' | 'failed';

export const DownloaderApp: FC = () => {
  const { t } = useTranslation();
  const [state, setState] = useState<DownloaderStateSnapshot | null>(null);
  const [filter, setFilter] = useState<FilterTab>('all');
  const [isMaximized, setIsMaximized] = useState(false);

  // Add download modal
  const [showAddModal, setShowAddModal] = useState(false);
  const [addUrl, setAddUrl] = useState('');
  const [addFileName, setAddFileName] = useState('');
  const [addSaveDir, setAddSaveDir] = useState('');
  const [addConnections, setAddConnections] = useState(8);
  const [addError, setAddError] = useState<string | null>(null);

  // Browser handoff confirmation modal (P0)
  const [handoff, setHandoff] = useState<BrowserHandoffPayload | null>(null);
  const [handoffFileName, setHandoffFileName] = useState('');
  const [handoffSaveDir, setHandoffSaveDir] = useState('');
  const [handoffConnections, setHandoffConnections] = useState(8);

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

  const handleOpenAddModal = () => {
    setAddUrl('');
    setAddFileName('');
    setAddSaveDir(state?.settings.default_save_dir || '');
    setAddConnections(state?.settings.max_connections || 8);
    setAddError(null);
    setShowAddModal(true);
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
      await bridgeRequest('downloader.remove', { id: task.id, deleteFile: false }, { silent: true });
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
                        <div className="dl-file-name" title={task.fileName}>
                          {task.fileName}
                        </div>
                        <div className="dl-file-sub">
                          <span>
                            {formatBytes(task.downloaded)} / {formatBytes(task.size)}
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
              <input
                type="url"
                autoFocus
                placeholder="https://example.com/archive.zip"
                value={addUrl}
                onChange={(e) => setAddUrl(e.target.value)}
              />
            </label>
            <label className="dl-field">
              <span>{t('downloader.fileNameLabel', 'File Name (Optional)')}</span>
              <input
                type="text"
                value={addFileName}
                onChange={(e) => setAddFileName(e.target.value)}
              />
            </label>
            <label className="dl-field">
              <span>{t('downloader.saveDirLabel', 'Save Folder')}</span>
              <div className="dl-field-row">
                <input
                  type="text"
                  value={addSaveDir}
                  onChange={(e) => setAddSaveDir(e.target.value)}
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
            </div>
            <label className="dl-field">
              <span>{t('downloader.fileNameLabel', 'File Name')}</span>
              <input
                type="text"
                value={handoffFileName}
                onChange={(e) => setHandoffFileName(e.target.value)}
              />
            </label>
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
    </div>
  );
};

export default DownloaderApp;
