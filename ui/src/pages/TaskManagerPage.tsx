/* ─────────────────────────────────────────────────────────────────────────────
 * TaskManagerPage.tsx — 设置中心：任务管理器配置与启动页
 * ───────────────────────────────────────────────────────────────────────────── */

import { useCallback, useEffect, useState, type FC } from 'react';
import { Activity, ExternalLink, Cpu, Network, LockOpen, ShieldCheck, RefreshCw, Shield } from 'lucide-react';
import { useTranslation } from 'react-i18next';
import { toast } from 'sonner';
import { HotkeyRecorder } from '../components/HotkeyRecorder';
import {
  Button,
  Card,
  PageSkeleton,
  Select,
  SettingGroup,
  SettingRow,
  Toggle,
} from '../components/UIKit';
import { bridgeRequest, useBridgeEvent } from '../hooks/useBridge';
import type {
  TaskManagerConfig,
  TaskManagerTab,
  TaskSystemIntegrationStatus,
} from '../taskmanager/types';

const DEFAULT_CONFIG: TaskManagerConfig = {
  enabled: true,
  hotkey: 'Ctrl+Alt+Esc',
  refreshIntervalMs: 1000,
  defaultTab: 'processes',
  confirmTerminate: true,
};

export const TaskManagerPage: FC = () => {
  const { t } = useTranslation();
  const [config, setConfig] = useState<TaskManagerConfig>(DEFAULT_CONFIG);
  const [sysIntegration, setSysIntegration] = useState<TaskSystemIntegrationStatus>({
    replaceSystemTaskManager: false,
    isElevated: false,
  });
  const [loading, setLoading] = useState(true);
  const [saving, setSaving] = useState(false);

  const loadConfig = useCallback(async () => {
    try {
      const [res, sys] = await Promise.all([
        bridgeRequest<TaskManagerConfig>('taskManager.getConfig', undefined, { silent: true }),
        bridgeRequest<TaskSystemIntegrationStatus>('taskManager.getSystemIntegration', undefined, { silent: true }),
      ]);
      if (res && typeof res.enabled === 'boolean') {
        setConfig(res);
      }
      if (sys && typeof sys.replaceSystemTaskManager === 'boolean') {
        setSysIntegration(sys);
      }
    } finally {
      setLoading(false);
    }
  }, []);

  useEffect(() => {
    void loadConfig();
  }, [loadConfig]);

  useBridgeEvent('taskManager:configChanged', (raw: unknown) => {
    if (raw && typeof raw === 'object') {
      setConfig((prev) => ({ ...prev, ...(raw as Partial<TaskManagerConfig>) }));
    }
  });

  useBridgeEvent('plugins:changed', (raw: unknown) => {
    if (raw && typeof raw === 'object') {
      const payload = raw as { id?: string; enabled?: boolean };
      if (payload.id === 'task_manager' && typeof payload.enabled === 'boolean') {
        setConfig((prev) => ({ ...prev, enabled: payload.enabled as boolean }));
      }
    }
  });

  const patchConfig = useCallback(async (patch: Partial<TaskManagerConfig>) => {
    const prev = config;
    const next = { ...config, ...patch };
    setConfig(next);
    setSaving(true);
    try {
      const res = await bridgeRequest<{ success?: boolean; config?: TaskManagerConfig }>(
        'taskManager.updateConfig',
        patch as unknown as Record<string, unknown>,
        { silent: true },
      );
      if (!res?.success) {
        setConfig(prev);
        toast.error(t('general.toastSaveFailed'));
        return;
      }
      if ('enabled' in patch || 'hotkey' in patch) {
        await bridgeRequest('taskManager.syncHotkey', undefined, { silent: true });
      }
      toast.success(t('general.toastSaved'));
    } catch {
      setConfig(prev);
      toast.error(t('general.toastSaveFailed'));
    } finally {
      setSaving(false);
    }
  }, [config, t]);

  const handleOpenWindow = useCallback(async () => {
    await bridgeRequest('taskManager.openWindow', undefined, { silent: true });
  }, []);

  const handleToggleReplaceTaskMgr = useCallback(async (enabled: boolean) => {
    setSaving(true);
    try {
      const res = await bridgeRequest<{
        success?: boolean;
        error?: string;
        replaceSystemTaskManager?: boolean;
      }>('taskManager.setReplaceSystemTaskManager', { enabled }, { silent: true });
      if (res?.success) {
        setSysIntegration((prev) => ({
          ...prev,
          replaceSystemTaskManager: Boolean(res.replaceSystemTaskManager),
        }));
        toast.success(
          enabled ? t('taskManager.toastReplacedSystem') : t('taskManager.toastRestoredSystem'),
        );
      } else {
        toast.error(res?.error || t('taskManager.toastActionFailed'));
      }
    } finally {
      setSaving(false);
    }
  }, [t]);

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

  if (loading) {
    return <PageSkeleton cards={2} rowsPerCard={3} />;
  }

  return (
    <div style={{ display: 'flex', flexDirection: 'column', gap: '16px' }}>
      <SettingGroup
        title={t('taskManager.settingsLaunchTitle')}
        icon={<Activity size={18} strokeWidth={2.2} />}
      >
        <Card
          subtitle={t('taskManager.settingsLaunchDesc')}
          headerAction={
            <Button variant="primary" onClick={() => void handleOpenWindow()}>
              <ExternalLink size={15} />
              {t('taskManager.openWindowBtn')}
            </Button>
          }
        >
          <div
            style={{
              display: 'grid',
              gridTemplateColumns: 'repeat(auto-fit, minmax(200px, 1fr))',
              gap: '10px',
            }}
          >
            <div style={{ display: 'flex', alignItems: 'center', gap: '8px', color: 'var(--text-secondary)', fontSize: '0.86rem' }}>
              <Activity size={16} color="var(--primary)" />
              <span>{t('taskManager.featureProcesses')}</span>
            </div>
            <div style={{ display: 'flex', alignItems: 'center', gap: '8px', color: 'var(--text-secondary)', fontSize: '0.86rem' }}>
              <Cpu size={16} color="var(--info)" />
              <span>{t('taskManager.featurePerformance')}</span>
            </div>
            <div style={{ display: 'flex', alignItems: 'center', gap: '8px', color: 'var(--text-secondary)', fontSize: '0.86rem' }}>
              <Network size={16} color="var(--success)" />
              <span>{t('taskManager.featureConnections')}</span>
            </div>
            <div style={{ display: 'flex', alignItems: 'center', gap: '8px', color: 'var(--text-secondary)', fontSize: '0.86rem' }}>
              <LockOpen size={16} color="var(--warning)" />
              <span>{t('taskManager.featureLocks')}</span>
            </div>
          </div>
        </Card>
      </SettingGroup>

      <SettingGroup title={t('taskManager.settingsGeneralTitle')}>
        <Card>
          <SettingRow
            label={t('taskManager.enableModuleLabel')}
            description={t('taskManager.enableModuleDesc')}
          >
            <Toggle
              id="task-manager-enabled"
              checked={config.enabled}
              disabled={saving}
              onChange={(checked) => void patchConfig({ enabled: checked })}
            />
          </SettingRow>

          <SettingRow
            label={t('taskManager.hotkeyLabel')}
            description={t('taskManager.hotkeyDesc')}
          >
            <HotkeyRecorder
              id="task-manager-hotkey"
              value={config.hotkey}
              disabled={!config.enabled || saving}
              onChange={(value) => void patchConfig({ hotkey: value })}
            />
          </SettingRow>

          <SettingRow
            label={t('taskManager.refreshIntervalLabel')}
            description={t('taskManager.refreshIntervalDesc')}
          >
            <Select
              id="task-manager-interval"
              value={String(config.refreshIntervalMs)}
              disabled={saving}
              options={[
                { value: '500', label: t('taskManager.intervalFast') },
                { value: '1000', label: t('taskManager.intervalNormal') },
                { value: '2000', label: t('taskManager.intervalSlow') },
              ]}
              onChange={(v) => void patchConfig({ refreshIntervalMs: Number(v) })}
            />
          </SettingRow>

          <SettingRow
            label={t('taskManager.defaultTabLabel')}
            description={t('taskManager.defaultTabDesc')}
          >
            <Select
              id="task-manager-default-tab"
              value={config.defaultTab}
              disabled={saving}
              options={[
                { value: 'processes', label: t('taskManager.tabProcesses') },
                { value: 'performance', label: t('taskManager.tabPerformance') },
                { value: 'history', label: t('taskManager.tabHistory') },
                { value: 'connections', label: t('taskManager.tabConnections') },
                { value: 'services', label: t('taskManager.tabServices') },
                { value: 'startup', label: t('taskManager.tabStartup') },
                { value: 'locks', label: t('taskManager.tabLocks') },
              ]}
              onChange={(v) => void patchConfig({ defaultTab: v as TaskManagerTab })}
            />
          </SettingRow>

          <SettingRow
            label={t('taskManager.confirmTerminateLabel')}
            description={t('taskManager.confirmTerminateDesc')}
          >
            <Toggle
              id="task-manager-confirm-terminate"
              checked={config.confirmTerminate}
              disabled={saving}
              onChange={(checked) => void patchConfig({ confirmTerminate: checked })}
            />
          </SettingRow>
        </Card>
      </SettingGroup>

      <SettingGroup
        title={t('taskManager.settingsSystemTitle')}
        icon={<Shield size={18} strokeWidth={2.2} />}
      >
        <Card>
          <SettingRow
            label={t('taskManager.replaceSystemLabel')}
            description={t('taskManager.replaceSystemDesc')}
          >
            <Toggle
              id="task-manager-replace-system"
              checked={sysIntegration.replaceSystemTaskManager}
              disabled={saving}
              onChange={(checked) => void handleToggleReplaceTaskMgr(checked)}
            />
          </SettingRow>

          <SettingRow
            label={t('taskManager.restartExplorer')}
            description={t('taskManager.restartExplorerDesc')}
          >
            <Button variant="secondary" size="sm" onClick={() => void handleRestartExplorer()}>
              <RefreshCw size={14} />
              {t('taskManager.restartExplorer')}
            </Button>
          </SettingRow>
        </Card>
      </SettingGroup>

      <div
        style={{
          display: 'flex',
          alignItems: 'center',
          gap: '8px',
          padding: '2px 4px',
          color: 'var(--text-muted)',
          fontSize: '0.84rem',
        }}
      >
        <ShieldCheck size={16} color="var(--success)" style={{ flexShrink: 0 }} />
        <span>{t('taskManager.zeroResidentNotice')}</span>
      </div>
    </div>
  );
};
