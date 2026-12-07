/* ─────────────────────────────────────────────────────────────────────────────
 * taskmanager/Phase2Panels.tsx — 任务管理器二期视图组件
 *   1. HistoryPanel  — 历史性能回溯时间轴 + 点击时刻最忙进程归因
 *   2. ServicesPanel — Windows 服务管理 (启停/重启/启动类型)
 *   3. StartupPanel  — 开机启动项管理 (StartupApproved 无损启停/删除)
 *   4. RunTaskModal  — 运行新任务弹窗 (支持管理员提权与快捷命令)
 * ───────────────────────────────────────────────────────────────────────────── */

import { useCallback, useEffect, useMemo, useRef, useState, type FC, type MouseEvent } from 'react';
import {
  Clock,
  Play,
  Power,
  RefreshCw,
  RotateCw,
  Search,
  Shield,
  Square,
  Terminal,
  Trash2,
  X,
} from 'lucide-react';
import { useTranslation } from 'react-i18next';
import { toast } from 'sonner';
import { CodeBadge } from '../components/UIKit';
import { bridgeRequest } from '../hooks/useBridge';
import { SparklineChart } from './SparklineChart';
import { useVirtualRows } from './useVirtualRows';
import {
  formatBytes,
  formatRate,
  type TaskHistoryPoint,
  type TaskServiceEntry,
  type TaskStartupItem,
} from './types';

function formatEpochTime(epochMs: number): string {
  const d = new Date(epochMs);
  const pad = (n: number) => String(n).padStart(2, '0');
  return `${pad(d.getMonth() + 1)}-${pad(d.getDate())} ${pad(d.getHours())}:${pad(d.getMinutes())}:${pad(d.getSeconds())}`;
}

/* ── 1. 历史回溯面板 ──────────────────────────────────────────────────────── */

const HISTORY_RANGES: Array<{ minutes: number; key: string }> = [
  { minutes: 15, key: 'taskManager.range15m' },
  { minutes: 60, key: 'taskManager.range1h' },
  { minutes: 360, key: 'taskManager.range6h' },
  { minutes: 1440, key: 'taskManager.range24h' },
  { minutes: 4320, key: 'taskManager.range3d' },
  { minutes: 10080, key: 'taskManager.range7d' },
];

// 模块级保活缓存：切换侧边栏标签页时 0ms 立即渲染上次数据，后台静默刷新，彻底消除切页卡顿与白屏
const cachedHistoryByRange = new Map<number, TaskHistoryPoint[]>();
let cachedServicesList: TaskServiceEntry[] = [];
let cachedStartupList: TaskStartupItem[] = [];

export const HistoryPanel: FC = () => {
  const { t } = useTranslation();
  const [rangeMinutes, setRangeMinutes] = useState(60);
  const [points, setPoints] = useState<TaskHistoryPoint[]>(() => cachedHistoryByRange.get(60) ?? []);
  const [selectedIdx, setSelectedIdx] = useState<number | null>(() => {
    const initial = cachedHistoryByRange.get(60);
    return initial && initial.length > 0 ? initial.length - 1 : null;
  });
  const [loading, setLoading] = useState(false);

  const loadHistory = useCallback(async (mins: number) => {
    setLoading(true);
    try {
      const res = await bridgeRequest<{ points?: TaskHistoryPoint[] }>(
        'taskManager.getHistory',
        { rangeMinutes: mins, maxPoints: 240 },
        { silent: true },
      );
      const list = Array.isArray(res?.points) ? res.points : [];
      cachedHistoryByRange.set(mins, list);
      setPoints(list);
      setSelectedIdx(list.length > 0 ? list.length - 1 : null);
    } finally {
      setLoading(false);
    }
  }, []);

  useEffect(() => {
    const kick = window.setTimeout(() => {
      void loadHistory(rangeMinutes);
    }, 0);
    return () => window.clearTimeout(kick);
  }, [rangeMinutes, loadHistory]);

  const handleClear = useCallback(async () => {
    if (!window.confirm(t('taskManager.confirmClearHistory'))) return;
    await bridgeRequest('taskManager.clearHistory', undefined, { silent: true });
    setPoints([]);
    setSelectedIdx(null);
    toast.success(t('taskManager.toastHistoryCleared'));
  }, [t]);

  const cpuSeries = useMemo(() => points.map((p) => p.cpuPct), [points]);
  const memSeries = useMemo(() => points.map((p) => p.memPct), [points]);
  const activePoint = selectedIdx !== null && selectedIdx >= 0 && selectedIdx < points.length
    ? points[selectedIdx]
    : null;

  const handleChartClick = (e: MouseEvent<HTMLDivElement>) => {
    if (points.length === 0) return;
    const rect = e.currentTarget.getBoundingClientRect();
    const ratio = Math.max(0, Math.min(1, (e.clientX - rect.left) / Math.max(1, rect.width)));
    const idx = Math.min(points.length - 1, Math.round(ratio * (points.length - 1)));
    setSelectedIdx(idx);
  };

  return (
    <>
      <section className="tm-toolbar">
        <div className="tm-toolbar-group">
          <div className="tm-segmented">
            {HISTORY_RANGES.map((r) => (
              <button
                key={r.minutes}
                type="button"
                className={`tm-seg-btn ${rangeMinutes === r.minutes ? 'tm-seg-btn--active' : ''}`}
                onClick={() => setRangeMinutes(r.minutes)}
              >
                {t(r.key as never)}
              </button>
            ))}
          </div>
        </div>
        <div className="tm-toolbar-group">
          <button
            type="button"
            className="tm-action-btn"
            disabled={loading}
            onClick={() => void loadHistory(rangeMinutes)}
          >
            <RefreshCw size={14} />
            {t('taskManager.refresh')}
          </button>
          <button
            type="button"
            className="tm-action-btn tm-action-btn--danger"
            disabled={points.length === 0}
            onClick={() => void handleClear()}
          >
            <Trash2 size={14} />
            {t('taskManager.clearHistory')}
          </button>
        </div>
      </section>

      {points.length === 0 ? (
        <section className="tm-table-panel">
          <div className="tm-empty-state">
            <Clock size={30} />
            <div>{t('taskManager.historyEmptyHint')}</div>
          </div>
        </section>
      ) : (
        <>
          <section className="tm-chart-frame tm-history-chart" onClick={handleChartClick}>
            <div className="tm-history-chart-head">
              <span>{t('taskManager.historyClickHint')}</span>
              {activePoint && (
                <CodeBadge>{formatEpochTime(activePoint.epochMs)}</CodeBadge>
              )}
            </div>
            <div className="tm-history-canvas-wrap">
              <SparklineChart
                values={cpuSeries}
                secondaryValues={memSeries}
                maxValue={100}
                height={170}
                colorVar="var(--primary)"
                secondaryColorVar="var(--info)"
              />
              {selectedIdx !== null && points.length > 1 && (
                <div
                  className="tm-history-cursor"
                  style={{ left: `${(selectedIdx / (points.length - 1)) * 100}%` }}
                />
              )}
            </div>
          </section>

          {activePoint && (
            <section className="tm-history-summary-bar">
              <div className="tm-history-stat">
                <span className="tm-metric-label">{t('taskManager.cpu')}</span>
                <span className="tm-metric-val">{activePoint.cpuPct.toFixed(1)}%</span>
              </div>
              <div className="tm-history-stat">
                <span className="tm-metric-label">{t('taskManager.memory')}</span>
                <span className="tm-metric-val">{activePoint.memPct.toFixed(1)}%</span>
              </div>
              <div className="tm-history-stat">
                <span className="tm-metric-label">{t('taskManager.disk')}</span>
                <span className="tm-metric-val">
                  {formatRate(activePoint.diskReadBps + activePoint.diskWriteBps)}
                </span>
              </div>
              <div className="tm-history-stat">
                <span className="tm-metric-label">{t('taskManager.network')}</span>
                <span className="tm-metric-val">
                  {formatRate(activePoint.netRecvBps + activePoint.netSendBps)}
                </span>
              </div>
            </section>
          )}

          <section className="tm-table-panel">
            <div className="tm-table-scroll">
              <table className="tm-table">
                <colgroup>
                  <col style={{ width: '44%' }} />
                  <col style={{ width: '16%' }} />
                  <col style={{ width: '20%' }} />
                  <col style={{ width: '20%' }} />
                </colgroup>
                <thead>
                  <tr>
                    <th>{t('taskManager.historyTopProcesses')}</th>
                    <th>PID</th>
                    <th>CPU</th>
                    <th>{t('taskManager.colMemory')}</th>
                  </tr>
                </thead>
                <tbody>
                  {(activePoint?.topProcs ?? []).map((p) => (
                    <tr key={`${p.pid}-${p.name}`}>
                      <td className="tm-proc-title">{p.name}</td>
                      <td className="tm-td-mono">{p.pid}</td>
                      <td className="tm-td-mono">{p.cpuPct.toFixed(1)}%</td>
                      <td className="tm-td-mono">{formatBytes(p.memBytes)}</td>
                    </tr>
                  ))}
                </tbody>
              </table>
            </div>
          </section>
        </>
      )}
    </>
  );
};

/* ── 2. Windows 服务管理面板 ──────────────────────────────────────────────── */

export const ServicesPanel: FC = () => {
  const { t } = useTranslation();
  const [services, setServices] = useState<TaskServiceEntry[]>(() => cachedServicesList);
  const [query, setQuery] = useState('');
  const [statusFilter, setStatusFilter] = useState<'all' | 'running' | 'stopped'>('all');
  const [loading, setLoading] = useState(false);
  const scrollRef = useRef<HTMLDivElement | null>(null);

  const loadServices = useCallback(async () => {
    setLoading(true);
    try {
      const res = await bridgeRequest<{ services?: TaskServiceEntry[] }>(
        'taskManager.getServices',
        undefined,
        { silent: true },
      );
      if (Array.isArray(res?.services)) {
        cachedServicesList = res.services;
        setServices(res.services);
      }
    } finally {
      setLoading(false);
    }
  }, []);

  useEffect(() => {
    const kick = window.setTimeout(() => {
      void loadServices();
    }, 0);
    return () => window.clearTimeout(kick);
  }, [loadServices]);

  const handleControl = useCallback(async (serviceName: string, action: 'start' | 'stop' | 'restart') => {
    const res = await bridgeRequest<{ success?: boolean; error?: string }>(
      'taskManager.controlService',
      { serviceName, action },
      { silent: true },
    );
    if (res?.success) {
      toast.success(t('taskManager.toastServiceUpdated'));
      void loadServices();
    } else {
      toast.error(res?.error || t('taskManager.toastActionFailed'));
    }
  }, [loadServices, t]);

  const handleStartType = useCallback(async (serviceName: string, startType: string) => {
    const res = await bridgeRequest<{ success?: boolean; error?: string }>(
      'taskManager.setServiceStartType',
      { serviceName, startType },
      { silent: true },
    );
    if (res?.success) {
      toast.success(t('taskManager.toastServiceUpdated'));
      void loadServices();
    } else {
      toast.error(res?.error || t('taskManager.toastActionFailed'));
    }
  }, [loadServices, t]);

  const filtered = useMemo(() => {
    const q = query.trim().toLowerCase();
    return services.filter((s) => {
      if (statusFilter === 'running' && s.status !== 'running') return false;
      if (statusFilter === 'stopped' && s.status !== 'stopped') return false;
      if (!q) return true;
      return (
        s.serviceName.toLowerCase().includes(q) ||
        s.displayName.toLowerCase().includes(q) ||
        String(s.pid).includes(q)
      );
    });
  }, [services, query, statusFilter]);

  const svcVirtual = useVirtualRows(scrollRef, filtered.length, 38, 8);
  const visibleServices = useMemo(
    () => filtered.slice(svcVirtual.startIndex, svcVirtual.endIndex),
    [filtered, svcVirtual.startIndex, svcVirtual.endIndex],
  );

  return (
    <>
      <section className="tm-toolbar">
        <div className="tm-toolbar-group">
          <div className="tm-search-box">
            <Search size={15} />
            <input
              className="tm-search-input"
              value={query}
              onChange={(e) => setQuery(e.target.value)}
              placeholder={t('taskManager.searchServicePlaceholder')}
            />
          </div>
          <div className="tm-segmented">
            {(['all', 'running', 'stopped'] as const).map((f) => (
              <button
                key={f}
                type="button"
                className={`tm-seg-btn ${statusFilter === f ? 'tm-seg-btn--active' : ''}`}
                onClick={() => setStatusFilter(f)}
              >
                {f === 'all'
                  ? t('taskManager.filterAll')
                  : f === 'running'
                    ? t('taskManager.serviceRunning')
                    : t('taskManager.serviceStopped')}
              </button>
            ))}
          </div>
        </div>
        <div className="tm-toolbar-group">
          <button
            type="button"
            className="tm-action-btn"
            disabled={loading}
            onClick={() => void loadServices()}
          >
            <RefreshCw size={14} />
            {t('taskManager.refresh')}
          </button>
        </div>
      </section>

      <section className="tm-table-panel">
        <div ref={scrollRef} className="tm-table-scroll">
          <table className="tm-table">
            <colgroup>
              <col style={{ width: '20%' }} />
              <col style={{ width: '28%' }} />
              <col style={{ width: '9%' }} />
              <col style={{ width: '11%' }} />
              <col style={{ width: '14%' }} />
              <col style={{ width: '18%' }} />
            </colgroup>
            <thead>
              <tr>
                <th>{t('taskManager.colServiceName')}</th>
                <th>{t('taskManager.colDisplayName')}</th>
                <th>PID</th>
                <th>{t('taskManager.colState')}</th>
                <th>{t('taskManager.colStartType')}</th>
                <th>{t('taskManager.colActions')}</th>
              </tr>
            </thead>
            <tbody>
              {svcVirtual.topSpacerPx > 0 && (
                <tr className="tm-virtual-spacer" aria-hidden="true">
                  <td colSpan={6} style={{ height: `${svcVirtual.topSpacerPx}px`, padding: 0, border: 'none' }} />
                </tr>
              )}
              {visibleServices.map((svc) => (
                <tr key={svc.serviceName}>
                  <td className="tm-td-mono" title={svc.binaryPath}>{svc.serviceName}</td>
                  <td title={svc.displayName}>{svc.displayName}</td>
                  <td className="tm-td-mono">{svc.pid > 0 ? svc.pid : '--'}</td>
                  <td>
                    <span className={svc.status === 'running' ? 'tm-eco-badge' : 'tm-proc-sub'}>
                      {svc.status === 'running'
                        ? t('taskManager.serviceRunning')
                        : svc.status === 'stopped'
                          ? t('taskManager.serviceStopped')
                          : svc.status}
                    </span>
                  </td>
                  <td>
                    <select
                      className="tm-inline-select"
                      value={svc.startType}
                      onChange={(e) => void handleStartType(svc.serviceName, e.target.value)}
                      aria-label={t('taskManager.colStartType')}
                    >
                      <option value="auto">{t('taskManager.startAuto')}</option>
                      <option value="manual">{t('taskManager.startManual')}</option>
                      <option value="disabled">{t('taskManager.startDisabled')}</option>
                    </select>
                  </td>
                  <td>
                    <div className="tm-inline-actions">
                      {svc.status !== 'running' ? (
                        <button
                          type="button"
                          className="tm-action-btn"
                          style={{ height: '26px', padding: '0 8px' }}
                          onClick={() => void handleControl(svc.serviceName, 'start')}
                          title={t('taskManager.serviceStart')}
                        >
                          <Play size={13} />
                        </button>
                      ) : (
                        <>
                          <button
                            type="button"
                            className="tm-action-btn tm-action-btn--danger"
                            style={{ height: '26px', padding: '0 8px' }}
                            onClick={() => void handleControl(svc.serviceName, 'stop')}
                            title={t('taskManager.serviceStop')}
                          >
                            <Square size={12} />
                          </button>
                          <button
                            type="button"
                            className="tm-action-btn"
                            style={{ height: '26px', padding: '0 8px' }}
                            onClick={() => void handleControl(svc.serviceName, 'restart')}
                            title={t('taskManager.serviceRestart')}
                          >
                            <RotateCw size={13} />
                          </button>
                        </>
                      )}
                    </div>
                  </td>
                </tr>
              ))}
              {svcVirtual.bottomSpacerPx > 0 && (
                <tr className="tm-virtual-spacer" aria-hidden="true">
                  <td colSpan={6} style={{ height: `${svcVirtual.bottomSpacerPx}px`, padding: 0, border: 'none' }} />
                </tr>
              )}
            </tbody>
          </table>
        </div>
      </section>
    </>
  );
};

/* ── 3. 开机启动项面板 ────────────────────────────────────────────────────── */

export const StartupPanel: FC = () => {
  const { t } = useTranslation();
  const [items, setItems] = useState<TaskStartupItem[]>(() => cachedStartupList);
  const [query, setQuery] = useState('');
  const [loading, setLoading] = useState(false);

  const loadItems = useCallback(async () => {
    setLoading(true);
    try {
      const res = await bridgeRequest<{ items?: TaskStartupItem[] }>(
        'taskManager.getStartupItems',
        undefined,
        { silent: true },
      );
      if (Array.isArray(res?.items)) {
        cachedStartupList = res.items;
        setItems(res.items);
      }
    } finally {
      setLoading(false);
    }
  }, []);

  useEffect(() => {
    const kick = window.setTimeout(() => {
      void loadItems();
    }, 0);
    return () => window.clearTimeout(kick);
  }, [loadItems]);

  const handleToggle = useCallback(async (item: TaskStartupItem) => {
    const nextEnabled = !item.enabled;
    const res = await bridgeRequest<{ success?: boolean; error?: string }>(
      'taskManager.setStartupItemEnabled',
      { id: item.id, enabled: nextEnabled },
      { silent: true },
    );
    if (res?.success) {
      toast.success(t('taskManager.toastStartupUpdated'));
      void loadItems();
    } else {
      toast.error(res?.error || t('taskManager.toastActionFailed'));
    }
  }, [loadItems, t]);

  const handleDelete = useCallback(async (item: TaskStartupItem) => {
    if (!window.confirm(t('taskManager.confirmDeleteStartup', { name: item.name }))) return;
    const res = await bridgeRequest<{ success?: boolean; error?: string }>(
      'taskManager.deleteStartupItem',
      { id: item.id },
      { silent: true },
    );
    if (res?.success) {
      toast.success(t('taskManager.toastStartupDeleted'));
      void loadItems();
    } else {
      toast.error(res?.error || t('taskManager.toastActionFailed'));
    }
  }, [loadItems, t]);

  const filtered = useMemo(() => {
    const q = query.trim().toLowerCase();
    if (!q) return items;
    return items.filter((it) =>
      it.name.toLowerCase().includes(q) ||
      it.command.toLowerCase().includes(q) ||
      it.location.toLowerCase().includes(q));
  }, [items, query]);

  return (
    <>
      <section className="tm-toolbar">
        <div className="tm-toolbar-group">
          <div className="tm-search-box">
            <Search size={15} />
            <input
              className="tm-search-input"
              value={query}
              onChange={(e) => setQuery(e.target.value)}
              placeholder={t('taskManager.searchStartupPlaceholder')}
            />
          </div>
        </div>
        <div className="tm-toolbar-group">
          <button
            type="button"
            className="tm-action-btn"
            disabled={loading}
            onClick={() => void loadItems()}
          >
            <RefreshCw size={14} />
            {t('taskManager.refresh')}
          </button>
        </div>
      </section>

      <section className="tm-table-panel">
        <div className="tm-table-scroll">
          <table className="tm-table">
            <colgroup>
              <col style={{ width: '22%' }} />
              <col style={{ width: '16%' }} />
              <col style={{ width: '38%' }} />
              <col style={{ width: '10%' }} />
              <col style={{ width: '14%' }} />
            </colgroup>
            <thead>
              <tr>
                <th>{t('taskManager.colName')}</th>
                <th>{t('taskManager.colLocation')}</th>
                <th>{t('taskManager.colCommand')}</th>
                <th>{t('taskManager.colState')}</th>
                <th>{t('taskManager.colActions')}</th>
              </tr>
            </thead>
            <tbody>
              {filtered.map((item) => (
                <tr key={item.id}>
                  <td className="tm-proc-title" title={item.name}>{item.name}</td>
                  <td className="tm-td-mono">{t(`taskManager.loc.${item.location}` as never)}</td>
                  <td className="tm-td-mono" title={item.command}>{item.command}</td>
                  <td>
                    <span className={item.enabled ? 'tm-eco-badge' : 'tm-proc-sub'}>
                      {item.enabled ? t('taskManager.enabled') : t('taskManager.disabled')}
                    </span>
                  </td>
                  <td>
                    <div className="tm-inline-actions">
                      <button
                        type="button"
                        className="tm-action-btn"
                        style={{ height: '26px', padding: '0 8px' }}
                        onClick={() => void handleToggle(item)}
                        title={item.enabled ? t('taskManager.disable') : t('taskManager.enable')}
                      >
                        <Power size={13} />
                      </button>
                      <button
                        type="button"
                        className="tm-action-btn tm-action-btn--danger"
                        style={{ height: '26px', padding: '0 8px' }}
                        onClick={() => void handleDelete(item)}
                        title={t('taskManager.delete')}
                      >
                        <Trash2 size={13} />
                      </button>
                    </div>
                  </td>
                </tr>
              ))}
            </tbody>
          </table>
        </div>
      </section>
    </>
  );
};

/* ── 4. 运行新任务弹窗 ────────────────────────────────────────────────────── */

export const RunTaskModal: FC<{ open: boolean; onClose: () => void }> = ({ open, onClose }) => {
  const { t } = useTranslation();
  const [command, setCommand] = useState('');
  const [runAsAdmin, setRunAsAdmin] = useState(false);
  const [running, setRunning] = useState(false);

  if (!open) return null;

  const handleRun = async () => {
    const trimmed = command.trim();
    if (!trimmed) return;
    setRunning(true);
    try {
      const res = await bridgeRequest<{ success?: boolean; error?: string }>(
        'taskManager.runNewTask',
        { commandLine: trimmed, runAsAdmin },
        { silent: true },
      );
      if (res?.success) {
        toast.success(t('taskManager.toastTaskLaunched'));
        setCommand('');
        onClose();
      } else {
        toast.error(res?.error || t('taskManager.toastActionFailed'));
      }
    } finally {
      setRunning(false);
    }
  };

  return (
    <div className="tm-modal-backdrop" onClick={onClose}>
      <div className="tm-modal" onClick={(e) => e.stopPropagation()}>
        <div className="tm-modal-head">
          <div className="tm-spark-label">
            <Terminal size={16} />
            <span>{t('taskManager.runNewTask')}</span>
          </div>
          <button type="button" className="titlebar__pill-btn" onClick={onClose} aria-label={t('taskManager.close')}>
            <X size={15} />
          </button>
        </div>

        <div className="tm-search-box" style={{ width: '100%' }}>
          <Terminal size={15} />
          <input
            className="tm-search-input"
            autoFocus
            value={command}
            onChange={(e) => setCommand(e.target.value)}
            onKeyDown={(e) => {
              if (e.key === 'Enter') void handleRun();
              if (e.key === 'Escape') onClose();
            }}
            placeholder={t('taskManager.runTaskPlaceholder')}
          />
        </div>

        <div className="tm-quick-cmds">
          {['wt', 'powershell', 'cmd', 'explorer', 'regedit', 'services.msc'].map((preset) => (
            <button
              key={preset}
              type="button"
              className="tm-seg-btn"
              onClick={() => setCommand(preset)}
            >
              {preset}
            </button>
          ))}
        </div>

        <label className="tm-checkbox-row">
          <input
            type="checkbox"
            checked={runAsAdmin}
            onChange={(e) => setRunAsAdmin(e.target.checked)}
          />
          <Shield size={14} />
          <span>{t('taskManager.runWithAdmin')}</span>
        </label>

        <div className="tm-modal-actions">
          <button type="button" className="tm-action-btn" onClick={onClose}>
            {t('taskManager.cancel')}
          </button>
          <button
            type="button"
            className="tm-action-btn tm-action-btn--primary"
            disabled={running || !command.trim()}
            onClick={() => void handleRun()}
          >
            <Play size={14} />
            {t('taskManager.runNow')}
          </button>
        </div>
      </div>
    </div>
  );
};
