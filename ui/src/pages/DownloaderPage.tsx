/* ─────────────────────────────────────────────────────────────────────────────
 * DownloaderPage.tsx — 设置中心：下载管理器与浏览器接管配置页
 * ───────────────────────────────────────────────────────────────────────────── */

import { useCallback, useEffect, useState, type FC } from 'react';
import {
  CheckCircle2,
  Download,
  ExternalLink,
  FolderOpen,
  Globe,
  RefreshCw,
  ShieldCheck,
  Wrench,
  AlertCircle,
} from 'lucide-react';
import { useTranslation } from 'react-i18next';
import { toast } from 'sonner';
import {
  Button,
  Card,
  CodeBadge,
  PageSkeleton,
  SettingGroup,
  SettingRow,
  Toggle,
} from '../components/UIKit';
import { bridgeRequest, useBridgeEvent } from '../hooks/useBridge';
import type {
  BrowserIntegrationStatus,
  DownloaderSettings,
  DownloaderStateSnapshot,
} from '../downloader/types';

export const DownloaderPage: FC = () => {
  const { t } = useTranslation();
  const [settings, setSettings] = useState<DownloaderSettings | null>(null);
  const [browserStatus, setBrowserStatus] = useState<BrowserIntegrationStatus | null>(null);
  const [loading, setLoading] = useState(true);
  const [busyAction, setBusyAction] = useState<string | null>(null);

  const loadAll = useCallback(async () => {
    try {
      const [stateRes, browserRes] = await Promise.all([
        bridgeRequest<DownloaderStateSnapshot>('downloader.getState', undefined, { silent: true }),
        bridgeRequest<BrowserIntegrationStatus>('downloader.browserStatus', undefined, { silent: true }),
      ]);
      if (stateRes && stateRes.settings) {
        setSettings(stateRes.settings);
      }
      if (browserRes && typeof browserRes.nmhostFound === 'boolean') {
        setBrowserStatus(browserRes);
      }
    } finally {
      setLoading(false);
    }
  }, []);

  useEffect(() => {
    void loadAll();
  }, [loadAll]);

  useBridgeEvent('downloader:stateChanged', (raw: unknown) => {
    if (raw && typeof raw === 'object') {
      const snap = raw as DownloaderStateSnapshot;
      if (snap.settings) {
        setSettings(snap.settings);
      }
    }
  });

  const patchSettings = useCallback(
    async (patch: Partial<DownloaderSettings>) => {
      if (!settings) return;
      const prev = settings;
      setSettings({ ...settings, ...patch });
      try {
        const res = await bridgeRequest<{ ok?: boolean; data?: DownloaderSettings; error?: string }>(
          'downloader.updateSettings',
          patch as Record<string, unknown>,
          { silent: true },
        );
        if (res && res.ok === false) {
          setSettings(prev);
          toast.error(res.error || t('downloader.saveFailed', 'Failed to save downloader settings'));
        } else if (res?.data) {
          setSettings(res.data);
        }
      } catch {
        setSettings(prev);
      }
    },
    [settings, t],
  );

  const handleBrowserAction = useCallback(
    async (action: 'register' | 'repair' | 'unregister') => {
      setBusyAction(action);
      try {
        const method =
          action === 'register'
            ? 'downloader.browserRegister'
            : action === 'repair'
              ? 'downloader.browserRepair'
              : 'downloader.browserUnregister';
        const res = await bridgeRequest<{ ok?: boolean; data?: BrowserIntegrationStatus; error?: string }>(
          method,
          undefined,
          { silent: true },
        );
        if (res && res.ok === false) {
          toast.error(res.error || t('downloader.browserActionFailed', 'Browser registration failed'));
        } else {
          if (res?.data) {
            setBrowserStatus(res.data);
          } else {
            await loadAll();
          }
          toast.success(t('downloader.browserActionSuccess', 'Browser integration updated'));
        }
      } finally {
        setBusyAction(null);
      }
    },
    [loadAll, t],
  );

  if (loading || !settings) {
    return <PageSkeleton />;
  }

  return (
    <div style={{ display: 'flex', flexDirection: 'column', gap: '18px' }}>
      {/* 顶部快捷操作栏：打开独立下载管理器窗口 */}
      <Card>
        <div
          style={{
            display: 'flex',
            alignItems: 'center',
            justifyContent: 'space-between',
            gap: '16px',
            flexWrap: 'wrap',
          }}
        >
          <div style={{ display: 'flex', alignItems: 'center', gap: '12px' }}>
            <Download size={22} />
            <div>
              <div style={{ fontSize: '1rem', fontWeight: 650 }}>
                {t('downloader.heroTitle', 'Multi-Segment Download Manager')}
              </div>
              <div style={{ fontSize: '0.86rem', opacity: 0.78, marginTop: '2px' }}>
                {t(
                  'downloader.heroDesc',
                  'Powered by Mister Download Manager (GPL-3.0) with native Chrome / Edge / Firefox takeover',
                )}
              </div>
            </div>
          </div>
          <Button
            variant="primary"
            onClick={() => void bridgeRequest('downloader.openWindow', undefined, { silent: true })}
          >
            <ExternalLink size={15} />
            <span>{t('downloader.openWindow', 'Open Download Manager')}</span>
          </Button>
        </div>
      </Card>

      {/* P0 核心区块：浏览器接管状态与一键配置 */}
      <SettingGroup title={t('downloader.browserSectionTitle', 'Browser Download Takeover (Priority)')}>
        <Card>
        <SettingRow
          label={t('downloader.browserHostStatus', 'Native Messaging Host Status')}
          description={
            browserStatus?.nmhostFound
              ? t('downloader.browserHostFound', 'Native host binary ready beside application')
              : t(
                  'downloader.browserHostMissing',
                  'misterdownloadmanager-nmhost.exe not found yet; rebuild deployment bundle',
                )
          }
        >
          <div style={{ display: 'flex', alignItems: 'center', gap: '8px', flexWrap: 'wrap' }}>
            {browserStatus?.registered ? (
              <span style={{ display: 'inline-flex', alignItems: 'center', gap: '6px', fontWeight: 600 }}>
                <CheckCircle2 size={16} />
                {t('downloader.registered', 'Registered')}
              </span>
            ) : (
              <span style={{ display: 'inline-flex', alignItems: 'center', gap: '6px', fontWeight: 600 }}>
                <AlertCircle size={16} />
                {t('downloader.notRegistered', 'Not Registered')}
              </span>
            )}
            <Button
              variant="primary"
              disabled={busyAction !== null || !browserStatus?.nmhostFound}
              onClick={() => void handleBrowserAction('register')}
            >
              <ShieldCheck size={14} />
              <span>{t('downloader.registerNow', 'Register Browsers')}</span>
            </Button>
            <Button
              variant="secondary"
              disabled={busyAction !== null || !browserStatus?.nmhostFound}
              onClick={() => void handleBrowserAction('repair')}
            >
              <Wrench size={14} />
              <span>{t('downloader.repairHost', 'Repair')}</span>
            </Button>
            <Button
              variant="secondary"
              disabled={busyAction !== null}
              onClick={() => void loadAll()}
            >
              <RefreshCw size={14} />
              <span>{t('downloader.refreshStatus', 'Refresh')}</span>
            </Button>
          </div>
        </SettingRow>

        <SettingRow
          label={t('downloader.installExtensionTitle', 'Install Browser Extension')}
          description={t(
            'downloader.installExtensionDesc',
            'Install from Chrome Web Store (Chrome/Edge/Brave), Firefox Add-ons, or load the bundled unpacked folder.',
          )}
        >
          <div style={{ display: 'flex', alignItems: 'center', gap: '8px', flexWrap: 'wrap' }}>
            <Button
              variant="secondary"
              onClick={() =>
                void bridgeRequest(
                  'downloader.openExtensionStore',
                  { url: browserStatus?.chromeStoreUrl || '' },
                  { silent: true },
                )
              }
            >
              <Globe size={14} />
              <span>{t('downloader.chromeEdgeStore', 'Chrome / Edge Store')}</span>
            </Button>
            <Button
              variant="secondary"
              onClick={() =>
                void bridgeRequest(
                  'downloader.openExtensionStore',
                  { url: browserStatus?.firefoxStoreUrl || '' },
                  { silent: true },
                )
              }
            >
              <Globe size={14} />
              <span>{t('downloader.firefoxStore', 'Firefox Add-ons')}</span>
            </Button>
            <Button
              variant="secondary"
              disabled={!browserStatus?.extensionFolderExists}
              onClick={() =>
                void bridgeRequest('downloader.openExtensionFolder', undefined, { silent: true })
              }
            >
              <FolderOpen size={14} />
              <span>{t('downloader.openLocalExtension', 'Unpacked Extension Folder')}</span>
            </Button>
          </div>
        </SettingRow>

        {browserStatus && browserStatus.seenBrowsers.length > 0 && (
          <SettingRow
            label={t('downloader.connectedBrowsers', 'Connected Browsers')}
            description={t(
              'downloader.connectedBrowsersDesc',
              'Browsers whose extension has successfully handshaked with FuyuKit.',
            )}
          >
            <div style={{ display: 'flex', alignItems: 'center', gap: '8px', flexWrap: 'wrap' }}>
              {browserStatus.seenBrowsers.map((b) => (
                <CodeBadge key={`${b.name}-${b.extensionVersion}`}>
                  {b.extensionVersion ? `${b.name} v${b.extensionVersion}` : b.name}
                </CodeBadge>
              ))}
            </div>
          </SettingRow>
        )}

        <SettingRow
          label={t('downloader.enableBrowserIntegration', 'Enable Browser Integration')}
          description={t(
            'downloader.enableBrowserIntegrationDesc',
            'Automatically intercept matching file downloads started in connected browsers.',
          )}
        >
          <Toggle
            id="downloader-browser-integration"
            checked={settings.advanced_integration}
            onChange={(checked) => void patchSettings({ advanced_integration: checked })}
          />
        </SettingRow>

        <SettingRow
          label={t('downloader.silentBrowserCapture', 'Start Intercepted Downloads Immediately')}
          description={t(
            'downloader.silentBrowserCaptureDesc',
            'When enabled, skip the confirmation dialog and start downloading to the default folder right away.',
          )}
        >
          <Toggle
            id="downloader-silent-capture"
            checked={settings.silent_browser_capture}
            onChange={(checked) => void patchSettings({ silent_browser_capture: checked })}
          />
        </SettingRow>

        <SettingRow
          label={t('downloader.captureMinKb', 'Minimum Takeover File Size (KB)')}
          description={t(
            'downloader.captureMinKbDesc',
            'Files smaller than this threshold stay with the browser (0 = take all sizes).',
          )}
        >
          <input
            type="number"
            min={0}
            max={1048576}
            value={settings.capture_min_kb}
            onChange={(e) =>
              void patchSettings({ capture_min_kb: Math.max(0, Number(e.target.value) || 0) })
            }
            style={{
              width: '110px',
              padding: '6px 10px',
              borderRadius: '8px',
              fontSize: '0.88rem',
              fontWeight: 550,
              fontFamily: 'var(--font-mono)',
            }}
          />
        </SettingRow>
        </Card>
      </SettingGroup>

      {/* 下载引擎参数 */}
      <SettingGroup title={t('downloader.engineSectionTitle', 'Download Engine')}>
        <Card>
        <SettingRow
          label={t('downloader.defaultSaveDir', 'Default Save Folder')}
          description={t('downloader.defaultSaveDirDesc', 'Where newly created downloads are saved by default.')}
        >
          <div style={{ display: 'flex', alignItems: 'center', gap: '8px', flexWrap: 'wrap' }}>
            <input
              type="text"
              value={settings.default_save_dir}
              onChange={(e) => setSettings({ ...settings, default_save_dir: e.target.value })}
              onBlur={(e) => void patchSettings({ default_save_dir: e.target.value.trim() })}
              style={{
                width: '260px',
                padding: '6px 10px',
                borderRadius: '8px',
                fontSize: '0.86rem',
                fontWeight: 550,
                fontFamily: 'var(--font-mono)',
              }}
            />
            <Button
              variant="secondary"
              onClick={() => {
                void bridgeRequest<{ success?: boolean; path?: string }>(
                  'system.browseFileLocksmithTarget',
                  { folder: true },
                  { silent: true },
                ).then((res) => {
                  if (res?.success && res.path) {
                    void patchSettings({ default_save_dir: res.path });
                  }
                });
              }}
            >
              <FolderOpen size={14} />
              <span>{t('downloader.browseFolder', 'Browse')}</span>
            </Button>
          </div>
        </SettingRow>

        <SettingRow
          label={t('downloader.maxConnections', 'Connections per Download')}
          description={t(
            'downloader.maxConnectionsDesc',
            'Number of parallel HTTP/FTP segments per file (1 to 32, default 8).',
          )}
        >
          <input
            type="number"
            min={1}
            max={32}
            value={settings.max_connections}
            onChange={(e) =>
              void patchSettings({
                max_connections: Math.max(1, Math.min(32, Number(e.target.value) || 8)),
              })
            }
            style={{
              width: '90px',
              padding: '6px 10px',
              borderRadius: '8px',
              fontSize: '0.88rem',
              fontWeight: 550,
              fontFamily: 'var(--font-mono)',
            }}
          />
        </SettingRow>

        <SettingRow
          label={t('downloader.maxConcurrent', 'Max Concurrent Downloads')}
          description={t('downloader.maxConcurrentDesc', 'Maximum number of active tasks running simultaneously.')}
        >
          <input
            type="number"
            min={1}
            max={16}
            value={settings.max_concurrent}
            onChange={(e) =>
              void patchSettings({
                max_concurrent: Math.max(1, Math.min(16, Number(e.target.value) || 3)),
              })
            }
            style={{
              width: '90px',
              padding: '6px 10px',
              borderRadius: '8px',
              fontSize: '0.88rem',
              fontWeight: 550,
              fontFamily: 'var(--font-mono)',
            }}
          />
        </SettingRow>

        <SettingRow
          label={t('downloader.globalSpeedLimit', 'Global Speed Limit (KB/s)')}
          description={t('downloader.globalSpeedLimitDesc', 'Set 0 for unlimited bandwidth.')}
        >
          <input
            type="number"
            min={0}
            max={1048576}
            value={settings.global_speed_limit_kbps}
            onChange={(e) =>
              void patchSettings({
                global_speed_limit_kbps: Math.max(0, Number(e.target.value) || 0),
              })
            }
            style={{
              width: '110px',
              padding: '6px 10px',
              borderRadius: '8px',
              fontSize: '0.88rem',
              fontWeight: 550,
              fontFamily: 'var(--font-mono)',
            }}
          />
        </SettingRow>
        </Card>
      </SettingGroup>
    </div>
  );
};
