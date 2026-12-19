import { useCallback, useEffect, useState, type CSSProperties, type FC } from 'react';
import { useTranslation } from 'react-i18next';
import { toast } from 'sonner';
import {
  AlertTriangle,
  AppWindow,
  BatteryCharging,
  Layers,
  LayoutGrid,
  Maximize2,
  Monitor,
  RefreshCw,
  RotateCcw,
} from 'lucide-react';
import {
  Badge,
  Button,
  Card,
  CodeBadge,
  ColorPickerInput,
  NumberInput,
  SettingGroup,
  Toggle,
} from '../components/UIKit';
import { bridgeRequest, useBridgeEvent } from '../hooks/useBridge';
import './TaskbarPage.css';

export type TaskbarMode = 'normal' | 'clear' | 'blur' | 'acrylic' | 'opaque';

export type TaskbarStateKey =
  | 'desktop'
  | 'visibleWindow'
  | 'maximized'
  | 'startMenu'
  | 'taskView'
  | 'batterySaver';

export interface TaskbarStateRule {
  enabled: boolean;
  mode: TaskbarMode;
  color: string; // #RRGGBBAA
  blurRadius: number;
}

export interface TaskbarConfig {
  showLine: boolean;
  desktop: TaskbarStateRule;
  visibleWindow: TaskbarStateRule;
  maximized: TaskbarStateRule;
  startMenu: TaskbarStateRule;
  taskView: TaskbarStateRule;
  batterySaver: TaskbarStateRule;
}

export interface TaskbarStatusSnapshot {
  running: boolean;
  isWindows11: boolean;
  attached: boolean;
  backend: 'none' | 'win11_tap' | 'win10_swca' | string;
  osBuild: number;
  monitorCount: number;
  activeState: string;
  activeMode: string;
  conflicts: string[];
  lastErrorHr: number;
  lastError: string;
  config: TaskbarConfig;
}

const DEFAULT_CONFIG: TaskbarConfig = {
  showLine: false,
  desktop: { enabled: true, mode: 'clear', color: '#00000000', blurRadius: 9 },
  visibleWindow: { enabled: false, mode: 'blur', color: '#1E293B66', blurRadius: 12 },
  maximized: { enabled: true, mode: 'normal', color: '#000000CC', blurRadius: 9 },
  startMenu: { enabled: true, mode: 'normal', color: '#000000CC', blurRadius: 9 },
  taskView: { enabled: true, mode: 'normal', color: '#000000CC', blurRadius: 9 },
  batterySaver: { enabled: false, mode: 'opaque', color: '#111827FF', blurRadius: 0 },
};

const DEFAULT_STATE: TaskbarStatusSnapshot = {
  running: false,
  isWindows11: true,
  attached: false,
  backend: 'none',
  osBuild: 0,
  monitorCount: 0,
  activeState: 'desktop',
  activeMode: 'normal',
  conflicts: [],
  lastErrorHr: 0,
  lastError: '',
  config: DEFAULT_CONFIG,
};

function splitRgbaHex(raw: string): { rgb: string; alpha: number } {
  const clean = (raw || '#00000000').replace(/^#/, '').trim();
  if (/^[0-9a-fA-F]{8}$/.test(clean)) {
    return {
      rgb: `#${clean.slice(0, 6).toUpperCase()}`,
      alpha: parseInt(clean.slice(6, 8), 16),
    };
  }
  if (/^[0-9a-fA-F]{6}$/.test(clean)) {
    return {
      rgb: `#${clean.toUpperCase()}`,
      alpha: 255,
    };
  }
  return { rgb: '#000000', alpha: 0 };
}

function joinRgbaHex(rgb: string, alpha: number): string {
  const cleanRgb = rgb.replace(/^#/, '').slice(0, 6).padEnd(6, '0').toUpperCase();
  const clamped = Math.max(0, Math.min(255, Math.round(alpha)));
  return `#${cleanRgb}${clamped.toString(16).padStart(2, '0').toUpperCase()}`;
}

function hexToRgbaCss(rgb: string, alpha: number): string {
  const clean = rgb.replace(/^#/, '').padEnd(6, '0');
  const r = parseInt(clean.slice(0, 2), 16);
  const g = parseInt(clean.slice(2, 4), 16);
  const b = parseInt(clean.slice(4, 6), 16);
  const a = Math.max(0, Math.min(1, alpha / 255));
  return `rgba(${r}, ${g}, ${b}, ${a.toFixed(2)})`;
}

function parseHexInput(raw: string): { rgb: string; alpha?: number } | null {
  const clean = raw.trim().replace(/^#/, '');
  if (/^[0-9a-fA-F]{3}$/.test(clean)) {
    const r = clean[0];
    const g = clean[1];
    const b = clean[2];
    return { rgb: `#${r}${r}${g}${g}${b}${b}`.toUpperCase() };
  }
  if (/^[0-9a-fA-F]{6}$/.test(clean)) {
    return { rgb: `#${clean.toUpperCase()}` };
  }
  if (/^[0-9a-fA-F]{8}$/.test(clean)) {
    return {
      rgb: `#${clean.slice(0, 6).toUpperCase()}`,
      alpha: parseInt(clean.slice(6, 8), 16),
    };
  }
  return null;
}

interface TaskbarColorFieldProps {
  id: string;
  rgb: string;
  alpha: number;
  fullHex: string;
  showAlpha: boolean;
  ariaLabel: string;
  onChange: (nextHex: string) => void;
}

const TaskbarColorField: FC<TaskbarColorFieldProps> = ({
  id,
  rgb,
  alpha,
  fullHex,
  showAlpha,
  ariaLabel,
  onChange,
}) => {
  const [draft, setDraft] = useState<string | null>(null);
  const swatchColor = showAlpha ? hexToRgbaCss(rgb, alpha) : rgb;
  const displayText = draft ?? rgb;

  const commitDraft = (raw: string) => {
    const parsed = parseHexInput(raw);
    if (parsed) {
      const nextAlpha = showAlpha ? (parsed.alpha ?? alpha) : 255;
      onChange(joinRgbaHex(parsed.rgb, nextAlpha));
    }
    setDraft(null);
  };

  return (
    <div className="tb-color-pill">
      <label
        className="tb-color-pill__swatch-wrap"
        htmlFor={id}
        title={fullHex}
      >
        <span
          className="tb-color-pill__swatch"
          style={{ backgroundColor: swatchColor }}
          aria-hidden="true"
        />
        <ColorPickerInput
          id={id}
          className="tb-color-pill__input"
          value={rgb}
          ariaLabel={ariaLabel}
          onChange={(nextRgb) =>
            onChange(joinRgbaHex(nextRgb, showAlpha ? alpha : 255))
          }
        />
      </label>
      <input
        type="text"
        className="tb-color-pill__hex-input"
        value={displayText}
        maxLength={9}
        spellCheck={false}
        autoComplete="off"
        aria-label={ariaLabel}
        title={fullHex}
        onFocus={() => setDraft(rgb)}
        onChange={(e) => {
          const val = e.target.value;
          setDraft(val);
          const clean = val.trim().replace(/^#/, '');
          if (/^[0-9a-fA-F]{6}$/.test(clean) || /^[0-9a-fA-F]{8}$/.test(clean)) {
            const parsed = parseHexInput(val);
            if (parsed) {
              const nextAlpha = showAlpha ? (parsed.alpha ?? alpha) : 255;
              onChange(joinRgbaHex(parsed.rgb, nextAlpha));
            }
          }
        }}
        onBlur={() => {
          if (draft !== null) commitDraft(draft);
        }}
        onKeyDown={(e) => {
          if (e.key === 'Enter') {
            commitDraft(e.currentTarget.value);
            e.currentTarget.blur();
          } else if (e.key === 'Escape') {
            setDraft(null);
            e.currentTarget.blur();
          }
        }}
      />
    </div>
  );
};

function normalizeSnapshot(raw: unknown): TaskbarStatusSnapshot {
  if (!raw || typeof raw !== 'object') {
    return DEFAULT_STATE;
  }
  const obj = raw as Partial<TaskbarStatusSnapshot>;
  const rawCfg = (obj.config && typeof obj.config === 'object' ? obj.config : {}) as Partial<TaskbarConfig>;
  return {
    running: Boolean(obj.running),
    isWindows11: Boolean(obj.isWindows11),
    attached: Boolean(obj.attached),
    backend: typeof obj.backend === 'string' ? obj.backend : 'none',
    osBuild: typeof obj.osBuild === 'number' ? obj.osBuild : 0,
    monitorCount: typeof obj.monitorCount === 'number' ? obj.monitorCount : 0,
    activeState: typeof obj.activeState === 'string' ? obj.activeState : 'desktop',
    activeMode: typeof obj.activeMode === 'string' ? obj.activeMode : 'normal',
    conflicts: Array.isArray(obj.conflicts) ? obj.conflicts.filter((c): c is string => typeof c === 'string') : [],
    lastErrorHr: typeof obj.lastErrorHr === 'number' ? obj.lastErrorHr : 0,
    lastError: typeof obj.lastError === 'string' ? obj.lastError : '',
    config: {
      showLine: typeof rawCfg.showLine === 'boolean' ? rawCfg.showLine : DEFAULT_CONFIG.showLine,
      desktop: { ...DEFAULT_CONFIG.desktop, ...(rawCfg.desktop ?? {}), enabled: true },
      visibleWindow: { ...DEFAULT_CONFIG.visibleWindow, ...(rawCfg.visibleWindow ?? {}) },
      maximized: { ...DEFAULT_CONFIG.maximized, ...(rawCfg.maximized ?? {}) },
      startMenu: { ...DEFAULT_CONFIG.startMenu, ...(rawCfg.startMenu ?? {}) },
      taskView: { ...DEFAULT_CONFIG.taskView, ...(rawCfg.taskView ?? {}) },
      batterySaver: { ...DEFAULT_CONFIG.batterySaver, ...(rawCfg.batterySaver ?? {}) },
    },
  };
}

interface StateMeta {
  key: TaskbarStateKey;
  alwaysEnabled?: boolean;
  icon: typeof Monitor;
}

const STATE_ITEMS: readonly StateMeta[] = [
  { key: 'desktop', alwaysEnabled: true, icon: Monitor },
  { key: 'visibleWindow', icon: AppWindow },
  { key: 'maximized', icon: Maximize2 },
  { key: 'startMenu', icon: LayoutGrid },
  { key: 'taskView', icon: Layers },
  { key: 'batterySaver', icon: BatteryCharging },
];

export const TaskbarPage: FC = () => {
  const { t } = useTranslation();
  const [status, setStatus] = useState<TaskbarStatusSnapshot>(DEFAULT_STATE);
  const [busy, setBusy] = useState(false);

  const getStateLabel = useCallback((stateKey: string): string => {
    switch (stateKey) {
      case 'desktop':       return t('taskbar.states.desktop.title', { defaultValue: 'Desktop' });
      case 'visibleWindow': return t('taskbar.states.visibleWindow.title', { defaultValue: 'Visible Window' });
      case 'maximized':     return t('taskbar.states.maximized.title', { defaultValue: 'Maximized Window' });
      case 'startMenu':     return t('taskbar.states.startMenu.title', { defaultValue: 'Start Menu & Search' });
      case 'taskView':      return t('taskbar.states.taskView.title', { defaultValue: 'Task View' });
      case 'batterySaver':  return t('taskbar.states.batterySaver.title', { defaultValue: 'Battery Saver' });
      default:              return stateKey;
    }
  }, [t]);

  const getStateDesc = useCallback((stateKey: TaskbarStateKey): string => {
    switch (stateKey) {
      case 'desktop':       return t('taskbar.states.desktop.desc', { defaultValue: 'Default appearance when no higher-priority state matches.' });
      case 'visibleWindow': return t('taskbar.states.visibleWindow.desc', { defaultValue: 'Applied when a normal non-minimized window is open on that monitor.' });
      case 'maximized':     return t('taskbar.states.maximized.desc', { defaultValue: 'Applied when a window is maximized on that monitor.' });
      case 'startMenu':     return t('taskbar.states.startMenu.desc', { defaultValue: 'Applied when the Start menu or Search panel is open on that monitor.' });
      case 'taskView':      return t('taskbar.states.taskView.desc', { defaultValue: 'Applied when Task View or Alt+Tab overview is active.' });
      case 'batterySaver':  return t('taskbar.states.batterySaver.desc', { defaultValue: 'Optional override when Windows Energy Saver is active.' });
    }
  }, [t]);

  const loadState = useCallback(async () => {
    try {
      const resp = await bridgeRequest('taskbar.getState', {}, { silent: true });
      setStatus(normalizeSnapshot(resp));
    } catch {
      // Module may be disabled or unavailable.
    }
  }, []);

  useEffect(() => {
    let active = true;
    bridgeRequest('taskbar.getState', {}, { silent: true })
      .then((resp) => {
        if (active) setStatus(normalizeSnapshot(resp));
      })
      .catch(() => {
        // Module may be disabled or unavailable.
      });
    return () => {
      active = false;
    };
  }, []);

  useBridgeEvent('taskbar:stateChanged', (data: unknown) => {
    setStatus(normalizeSnapshot(data));
  });

  const pushConfigPatch = useCallback(async (patch: Partial<TaskbarConfig>) => {
    setStatus((prev) => ({
      ...prev,
      config: {
        ...prev.config,
        ...patch,
      },
    }));
    try {
      const resp = await bridgeRequest('taskbar.updateConfig', patch, { silent: true });
      setStatus(normalizeSnapshot(resp));
    } catch {
      toast.error(t('taskbar.toast.updateFailed', { defaultValue: 'Failed to update taskbar appearance' }));
      void loadState();
    }
  }, [loadState, t]);

  const updateRule = useCallback((stateKey: TaskbarStateKey, partial: Partial<TaskbarStateRule>) => {
    const nextRule: TaskbarStateRule = {
      ...status.config[stateKey],
      ...partial,
    };
    if (stateKey === 'desktop') {
      nextRule.enabled = true;
    }
    void pushConfigPatch({ [stateKey]: nextRule } as Partial<TaskbarConfig>);
  }, [pushConfigPatch, status.config]);

  const handleRestore = useCallback(async () => {
    setBusy(true);
    try {
      await bridgeRequest('taskbar.restore', {}, { silent: true });
      toast.success(t('taskbar.toast.restored', { defaultValue: 'Restored default Windows taskbar appearance' }));
    } catch {
      toast.error(t('taskbar.toast.restoreFailed', { defaultValue: 'Failed to restore taskbar appearance' }));
    } finally {
      setBusy(false);
    }
  }, [t]);

  const handleReattach = useCallback(async () => {
    setBusy(true);
    try {
      await bridgeRequest('taskbar.reattach', {}, { silent: true });
      window.setTimeout(() => {
        void loadState();
      }, 350);
    } catch {
      toast.error(t('taskbar.toast.reattachFailed', { defaultValue: 'Failed to reattach taskbar engine' }));
    } finally {
      setBusy(false);
    }
  }, [loadState, t]);

  const modeOptions: Array<{ value: TaskbarMode; label: string }> = [
    { value: 'normal', label: t('taskbar.modes.normal', { defaultValue: 'Normal' }) },
    { value: 'clear', label: t('taskbar.modes.clear', { defaultValue: 'Clear' }) },
    { value: 'blur', label: t('taskbar.modes.blur', { defaultValue: 'Blur' }) },
    { value: 'acrylic', label: t('taskbar.modes.acrylic', { defaultValue: 'Acrylic' }) },
    { value: 'opaque', label: t('taskbar.modes.opaque', { defaultValue: 'Opaque' }) },
  ];

  const backendLabel =
    status.backend === 'win11_tap'
      ? t('taskbar.backendWin11Tap', { defaultValue: 'Win11 XAML TAP' })
      : status.backend === 'win10_swca'
        ? t('taskbar.backendWin10Swca', { defaultValue: 'Win10 Composition' })
        : t('taskbar.backendInactive', { defaultValue: 'Inactive' });

  const statusBadgeVariant = status.attached ? 'success' : status.conflicts.length > 0 ? 'warning' : 'muted';
  const statusBadgeText = status.attached
    ? t('taskbar.statusAttached', { defaultValue: 'Attached' })
    : status.conflicts.length > 0
      ? t('taskbar.statusConflict', { defaultValue: 'Conflict' })
      : t('taskbar.statusDetached', { defaultValue: 'Detached' });

  const hasConflict = status.conflicts.length > 0;
  const activeAlertClass = hasConflict ? 'tb-alert--warning' : 'tb-alert--danger';

  return (
    <div className="tb-page">
      <div className="tb-overview">
        <Card
          subtitle={t('taskbar.heroDesc', {
            defaultValue:
              'Core TranslucentTB ExplorerTAP engine for transparent, blur, acrylic, and solid taskbars with dynamic window states.',
          })}
          headerAction={
            <div className="tb-hero-actions">
              <Button
                variant="secondary"
                size="sm"
                disabled={busy}
                onClick={() => void handleReattach()}
              >
                <RefreshCw size={14} aria-hidden="true" />
                <span>{t('taskbar.actionReattach', { defaultValue: 'Retry Attach' })}</span>
              </Button>
              <Button
                variant="secondary"
                size="sm"
                disabled={busy}
                onClick={() => void handleRestore()}
              >
                <RotateCcw size={14} aria-hidden="true" />
                <span>{t('taskbar.actionRestore', { defaultValue: 'Restore Default' })}</span>
              </Button>
            </div>
          }
        >
          <div className="tb-telemetry-bar">
            <div className="tb-telemetry-bar__group">
              <Badge text={statusBadgeText} variant={statusBadgeVariant} />
              <span className="tb-telemetry-bar__meta">{backendLabel}</span>
              <span className="tb-telemetry-bar__sep" aria-hidden="true" />
              <span className="tb-telemetry-bar__meta">
                {t('taskbar.monitorCount', {
                  count: status.monitorCount,
                  defaultValue: '{{count}} displays',
                })}
              </span>
              <span className="tb-telemetry-bar__sep" aria-hidden="true" />
              <span className="tb-telemetry-bar__meta">
                {t('taskbar.activeStateLabel', {
                  state: getStateLabel(status.activeState),
                  defaultValue: 'Active: {{state}}',
                })}
              </span>
            </div>
            {status.osBuild > 0 && <CodeBadge variant="muted">{`Build ${status.osBuild}`}</CodeBadge>}
          </div>
        </Card>
      </div>

      {(hasConflict || status.lastError) && (
        <div className={`tb-alert ${activeAlertClass}`} role="alert">
          <AlertTriangle size={17} className="tb-alert__icon" aria-hidden="true" />
          <div className="tb-alert__body">
            <span className="tb-alert__title">
              {hasConflict
                ? t('taskbar.conflictTitle', { defaultValue: 'Potential taskbar tool conflict detected' })
                : t('taskbar.errorTitle', { defaultValue: 'Taskbar engine reported an issue' })}
            </span>
            {hasConflict && (
              <div className="tb-alert__list">
                {status.conflicts.map((name) => (
                  <CodeBadge key={name}>{name}</CodeBadge>
                ))}
              </div>
            )}
            <span className="tb-alert__desc">
              {hasConflict
                ? t('taskbar.conflictHint', {
                    defaultValue:
                      'Close conflicting taskbar tools. If ExplorerTAP.dll remains loaded after exiting TranslucentTB, restart Windows Explorer and click Retry Attach.',
                  })
                : status.lastError}
            </span>
          </div>
        </div>
      )}

      {status.isWindows11 && (
        <SettingGroup title={t('taskbar.groupGeneral', { defaultValue: 'Windows 11 Border' })}>
          <Card>
            <Toggle
              id="taskbar-show-line"
              label={t('taskbar.showLineTitle', { defaultValue: 'Show top taskbar hairline border' })}
              description={t('taskbar.showLineDesc', {
                defaultValue: 'Toggle the 1px divider line at the top edge of the Windows 11 taskbar.',
              })}
              checked={status.config.showLine}
              onChange={(checked) => void pushConfigPatch({ showLine: checked })}
            />
          </Card>
        </SettingGroup>
      )}

      <SettingGroup title={t('taskbar.groupStates', { defaultValue: 'Dynamic Appearance States' })}>
        <Card className="tb-rules-card">
          {STATE_ITEMS.map((item) => {
            const Icon = item.icon;
            const rule = status.config[item.key];
            const { rgb, alpha } = splitRgbaHex(rule.color);
            const showColor = rule.mode === 'blur' || rule.mode === 'acrylic' || rule.mode === 'opaque';
            const showAlpha = rule.mode === 'blur' || rule.mode === 'acrylic';
            const showBlur = rule.mode === 'blur';
            const hasParams = showColor || showAlpha || showBlur;
            const opacityPct = Math.round((alpha / 255) * 100);
            const isActiveState = status.attached && status.activeState === item.key;
            const sliderStyle = {
              background: `linear-gradient(to right, var(--primary) 0%, var(--primary) ${opacityPct}%, color-mix(in srgb, var(--text-primary) 14%, transparent) ${opacityPct}%, color-mix(in srgb, var(--text-primary) 14%, transparent) 100%)`,
            } as CSSProperties;

            return (
              <div
                key={item.key}
                className={`tb-rule-item${rule.enabled ? '' : ' tb-rule-item--disabled'}${isActiveState ? ' tb-rule-item--active' : ''}`}
              >
                <div className="tb-rule-item__header">
                  <div className="tb-rule-item__title-wrap">
                    <span className="tb-rule-item__icon-tile" aria-hidden="true">
                      <Icon size={16} strokeWidth={2} />
                    </span>
                    <div className="tb-rule-item__text">
                      <div className="tb-rule-item__title-row">
                        <h3 className="tb-rule-item__title">{getStateLabel(item.key)}</h3>
                        {isActiveState && (
                          <span
                            className="tb-rule-item__active-dot"
                            title={t('taskbar.activeStateLabel', {
                              state: getStateLabel(item.key),
                              defaultValue: 'Active: {{state}}',
                            })}
                            aria-label={t('taskbar.activeStateLabel', {
                              state: getStateLabel(item.key),
                              defaultValue: 'Active: {{state}}',
                            })}
                          />
                        )}
                      </div>
                      <p className="tb-rule-item__desc">{getStateDesc(item.key)}</p>
                    </div>
                  </div>
                  {!item.alwaysEnabled && (
                    <Toggle
                      id={`taskbar-state-${item.key}`}
                      checked={rule.enabled}
                      onChange={(checked) => updateRule(item.key, { enabled: checked })}
                    />
                  )}
                </div>

                {rule.enabled && (
                  <div className="tb-rule-item__body">
                    <div className="tb-mode-row">
                      <span className="tb-field-label">
                        {t('taskbar.fieldMode', { defaultValue: 'Appearance' })}
                      </span>
                      <div
                        className="uikit-segmented tb-mode-segmented"
                        role="radiogroup"
                        aria-label={`${getStateLabel(item.key)} ${t('taskbar.fieldMode', { defaultValue: 'Appearance' })}`}
                      >
                        {modeOptions.map((opt) => {
                          const selected = rule.mode === opt.value;
                          return (
                            <button
                              key={opt.value}
                              type="button"
                              role="radio"
                              aria-checked={selected}
                              className={`uikit-segmented__btn${selected ? ' uikit-segmented__btn--active' : ''}`}
                              onClick={() => updateRule(item.key, { mode: opt.value })}
                            >
                              {opt.label}
                            </button>
                          );
                        })}
                      </div>
                    </div>

                    {hasParams && (
                      <div className="tb-params-well">
                        {showColor && (
                          <div className="tb-param">
                            <span className="tb-field-label">
                              {t('taskbar.fieldColor', { defaultValue: 'Tint' })}
                            </span>
                            <TaskbarColorField
                              id={`taskbar-color-${item.key}`}
                              rgb={rgb}
                              alpha={alpha}
                              fullHex={rule.color}
                              showAlpha={showAlpha}
                              ariaLabel={`${getStateLabel(item.key)} ${t('taskbar.fieldColor', { defaultValue: 'Tint' })}`}
                              onChange={(nextHex) => updateRule(item.key, { color: nextHex })}
                            />
                          </div>
                        )}

                        {showAlpha && (
                          <div className="tb-param tb-param--slider">
                            <span className="tb-field-label">
                              {t('taskbar.fieldOpacity', { defaultValue: 'Opacity' })}
                            </span>
                            <div className="uikit-slider-control tb-slider-control">
                              <input
                                type="range"
                                className="uikit-slider-input"
                                style={sliderStyle}
                                min={0}
                                max={100}
                                value={opacityPct}
                                aria-label={`${getStateLabel(item.key)} ${t('taskbar.fieldOpacity', { defaultValue: 'Opacity' })}`}
                                onChange={(e) => {
                                  const nextPct = Number(e.target.value);
                                  const nextAlpha = Math.round((nextPct / 100) * 255);
                                  updateRule(item.key, { color: joinRgbaHex(rgb, nextAlpha) });
                                }}
                              />
                              <span className="uikit-slider-value tb-slider-value">{`${opacityPct}%`}</span>
                            </div>
                          </div>
                        )}

                        {showBlur && (
                          <div className="tb-param">
                            <span className="tb-field-label">
                              {t('taskbar.fieldBlur', { defaultValue: 'Blur' })}
                            </span>
                            <NumberInput
                              id={`taskbar-blur-${item.key}`}
                              value={rule.blurRadius}
                              min={0}
                              max={60}
                              step={1}
                              unit="px"
                              onChange={(next) => updateRule(item.key, { blurRadius: next })}
                            />
                          </div>
                        )}
                      </div>
                    )}
                  </div>
                )}
              </div>
            );
          })}
        </Card>
      </SettingGroup>
    </div>
  );
};
