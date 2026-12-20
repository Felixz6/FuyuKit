/* ─────────────────────────────────────────────────────────────────────────────
 * AppUninstallerPage.tsx — 设置中心：软件卸载器配置与启动页
 * ───────────────────────────────────────────────────────────────────────────── */

import { useCallback, useEffect, useState, type FC } from 'react';
import {
  Archive,
  ExternalLink,
  FolderOpen,
  LockOpen,
  Search,
  ShieldCheck,
  Trash2,
  Undo2,
} from 'lucide-react';
import { useTranslation } from 'react-i18next';
import { toast } from 'sonner';
import { HotkeyRecorder } from '../components/HotkeyRecorder';
import {
  Button,
  Card,
  PageSkeleton,
  SettingGroup,
  SettingRow,
  Toggle,
} from '../components/UIKit';
import { bridgeRequest, useBridgeEvent } from '../hooks/useBridge';
import type { AppUninstallerConfig } from '../uninstaller/types';

const DEFAULT_CONFIG: AppUninstallerConfig = {
  enabled: true,
  hotkey: '',
  useRecycleBin: true,
  createRegBackup: true,
  showSystemComponents: false,
  showUpdates: false,
};

export const AppUninstallerPage: FC = () => {
  const { t } = useTranslation();
  const [config, setConfig] = useState<AppUninstallerConfig>(DEFAULT_CONFIG);
  const [loading, setLoading] = useState(true);
  const [saving, setSaving] = useState(false);

  const loadConfig = useCallback(async () => {
    try {
      const res = await bridgeRequest<AppUninstallerConfig>(
        'appUninstaller.getConfig',
        undefined,
        { silent: true },
      );
      if (res && typeof res.enabled === 'boolean') {
        setConfig(res);
      }
    } finally {
      setLoading(false);
    }
  }, []);

  useEffect(() => {
    void loadConfig();
  }, [loadConfig]);

  useBridgeEvent('appUninstaller:configChanged', (raw: unknown) => {
    if (raw && typeof raw === 'object') {
      setConfig((prev) => ({ ...prev, ...(raw as Partial<AppUninstallerConfig>) }));
    }
  });

  useBridgeEvent('plugins:changed', (raw: unknown) => {
    if (raw && typeof raw === 'object') {
      const payload = raw as { id?: string; enabled?: boolean };
      if (payload.id === 'app_uninstaller' && typeof payload.enabled === 'boolean') {
        setConfig((prev) => ({ ...prev, enabled: payload.enabled as boolean }));
      }
    }
  });

  const patchConfig = useCallback(
    async (patch: Partial<AppUninstallerConfig>) => {
      const prev = config;
      setConfig({ ...config, ...patch });
      setSaving(true);
      try {
        const res = await bridgeRequest<{ success?: boolean; config?: AppUninstallerConfig }>(
          'appUninstaller.updateConfig',
          patch as unknown as Record<string, unknown>,
          { silent: true },
        );
        if (!res?.success) {
          setConfig(prev);
          toast.error(t('general.toastSaveFailed'));
          return;
        }
        toast.success(t('general.toastSaved'));
      } catch {
        setConfig(prev);
        toast.error(t('general.toastSaveFailed'));
      } finally {
        setSaving(false);
      }
    },
    [config, t],
  );

  const handleOpenWindow = useCallback(async () => {
    await bridgeRequest('appUninstaller.openWindow', undefined, { silent: true });
  }, []);

  const handleOpenBackups = useCallback(async () => {
    const res = await bridgeRequest<{ success?: boolean; error?: string }>(
      'appUninstaller.openBackupFolder',
      undefined,
      { silent: true },
    );
    if (!res?.success) {
      toast.error(res?.error || t('appUninstaller.toastActionFailed'));
    }
  }, [t]);

  if (loading) {
    return <PageSkeleton cards={2} rowsPerCard={3} />;
  }

  return (
    <div style={{ display: 'flex', flexDirection: 'column', gap: '16px' }}>
      <SettingGroup
        title={t('appUninstaller.settingsLaunchTitle')}
        icon={<Trash2 size={18} strokeWidth={2.2} />}
      >
        <Card
          subtitle={t('appUninstaller.settingsLaunchDesc')}
          headerAction={
            <Button variant="primary" onClick={() => void handleOpenWindow()}>
              <ExternalLink size={15} />
              {t('appUninstaller.openWindowBtn')}
            </Button>
          }
        >
          <div
            style={{
              display: 'grid',
              gridTemplateColumns: 'repeat(2, minmax(0, 1fr))',
              gap: '12px 24px',
            }}
          >
            <div style={{ display: 'flex', alignItems: 'center', gap: '8px', color: 'var(--text-secondary)', fontSize: '0.86rem' }}>
              <Search size={16} color="var(--primary)" style={{ flexShrink: 0 }} />
              <span>{t('appUninstaller.featureDualSource')}</span>
            </div>
            <div style={{ display: 'flex', alignItems: 'center', gap: '8px', color: 'var(--text-secondary)', fontSize: '0.86rem' }}>
              <Archive size={16} color="var(--danger)" style={{ flexShrink: 0 }} />
              <span>{t('appUninstaller.featureLeftovers')}</span>
            </div>
            <div style={{ display: 'flex', alignItems: 'center', gap: '8px', color: 'var(--text-secondary)', fontSize: '0.86rem' }}>
              <Undo2 size={16} color="var(--success)" style={{ flexShrink: 0 }} />
              <span>{t('appUninstaller.featureSafeRollback')}</span>
            </div>
            <div style={{ display: 'flex', alignItems: 'center', gap: '8px', color: 'var(--text-secondary)', fontSize: '0.86rem' }}>
              <LockOpen size={16} color="var(--warning)" style={{ flexShrink: 0 }} />
              <span>{t('appUninstaller.featureLocks')}</span>
            </div>
          </div>
        </Card>
      </SettingGroup>

      <SettingGroup title={t('appUninstaller.settingsGeneralTitle')}>
        <Card>
          <SettingRow
            label={t('appUninstaller.enableModuleLabel')}
            description={t('appUninstaller.enableModuleDesc')}
          >
            <Toggle
              id="app-uninstaller-enabled"
              checked={config.enabled}
              disabled={saving}
              onChange={(checked) => void patchConfig({ enabled: checked })}
            />
          </SettingRow>

          <SettingRow
            label={t('appUninstaller.hotkeyLabel')}
            description={t('appUninstaller.hotkeyDesc')}
          >
            <HotkeyRecorder
              id="app-uninstaller-hotkey"
              value={config.hotkey}
              disabled={!config.enabled || saving}
              onChange={(value) => void patchConfig({ hotkey: value })}
            />
          </SettingRow>

          <SettingRow
            label={t('appUninstaller.recycleBinLabel')}
            description={t('appUninstaller.recycleBinDesc')}
          >
            <Toggle
              id="app-uninstaller-recycle-bin"
              checked={config.useRecycleBin}
              disabled={saving}
              onChange={(checked) => void patchConfig({ useRecycleBin: checked })}
            />
          </SettingRow>

          <SettingRow
            label={t('appUninstaller.regBackupLabel')}
            description={t('appUninstaller.regBackupDesc')}
          >
            <Toggle
              id="app-uninstaller-reg-backup"
              checked={config.createRegBackup}
              disabled={saving}
              onChange={(checked) => void patchConfig({ createRegBackup: checked })}
            />
          </SettingRow>

          <SettingRow
            label={t('appUninstaller.backupFolderLabel')}
            description={t('appUninstaller.backupFolderDesc')}
          >
            <Button variant="secondary" size="sm" onClick={() => void handleOpenBackups()}>
              <FolderOpen size={14} />
              {t('appUninstaller.openBackupsBtn')}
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
        <span>{t('appUninstaller.zeroResidentNotice')}</span>
      </div>
    </div>
  );
};
