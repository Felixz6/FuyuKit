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
  Plus,
  RefreshCw,
  RotateCcw,
  ShieldCheck,
  Trash2,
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
  DownloadCategory,
  DownloaderSettings,
  DownloaderStateSnapshot,
} from '../downloader/types';

const KNOWN_BROWSERS = [
  'Google Chrome',
  'Microsoft Edge',
  'Mozilla Firefox',
  'Brave Browser',
  'Opera',
  'Zen Browser',
];

const DEFAULT_AUTO_TYPES_FALLBACK =
  '00* 3DM 3DS 3GP 3MF 7Z AAB AAC ABC ACE AFDESIGN AFPHOTO AI AIF AIFF APE APK APKM APKS APPIMAGE APPX APPXBUNDLE ARJ ARROW ARW ASF AU AVI AVRO AZW AZW3 BAK BAM BIN BLEND BZ BZ2 C4D CAB CAF CBR CBZ CCD CHD CKPT CPIO CR2 CR3 CRAM CSO DAE DAT DCM DDS DEB DFF DIVX DJVU DMG DNG DOC DOCX DSF DWG DXF EPS EPUB EXE EXR F3D F4V FASTA FASTQ FB2 FBX FEATHER FIG FITS FLAC FLATPAK FQ GCODE GCZ GEM GGML GGUF GLB GLTF GPKG GRIB GRIB2 GZ GZIP H5 HDF5 HDR IGES IGS IMG INDD IPA ISO ISZ JAR JOBLIB JSONL KERAS KRA LAS LAZ LLAMAFILE LWO LZ LZ4 LZH LZMA M2T M2TS M2V M4A M4B M4V MA MAT MAX MB MBTILES MDF MDS MID MIDI MKA MKV MLMODEL MOBI MOV MP3 MP4 MPA MPE MPEG MPG MSI MSIX MSIXBUNDLE MSP MSU MTS MXF NC NDJSON NEF NEMO NII NPY NPZ NRG NSP NSZ NUPKG OBJ ODP ODS ODT OGG OGM OGV ONNX OPUS ORC ORF OTF OVA OVF PAK PARQUET PB PBF PDF PICKLE PK3 PK4 PKG PKL PLJ PLY POTX PPS PPSX PPT PPTX PSB PSD PT PTH QCOW QCOW2 QT R0* R1* R2* R3* R4* R5* R6* R7* R8* R9* RA RAF RAR RDS RM RMVB RPM RTF RUN RVZ RW2 SAFETENSORS SEA SF2 SFZ SHP SIT SITX SKETCH SKP SLDASM SLDPRT SNAP SQLITE SQLITE3 STEP STL STP TAR TBZ TBZ2 TFLITE TGA TGZ TIF TIFF TLZ TORRENT TTA TTC TTF TXZ TZST UNITYPACKAGE USD USDA USDC USDZ VDB VDI VHD VHDX VMDK VOB VPK VSIX WAV WBFS WEBM WHL WIM WMA WMV WRL WTV WUA WV X3D XAPK XCF XCI XLS XLSB XLSM XLSX XZ Z Z0* ZIP ZIPX ZPR ZST ZTL';

const DEFAULT_EXCLUDED_SITES_FALLBACK =
  '*.update.microsoft.com download.windowsupdate.com *.download.windowsupdate.com siteseal.thawte.com ecom.cimetz.com *.voice2page.com';

const DEFAULT_CATEGORIES_FALLBACK: DownloadCategory[] = [
  {
    id: 'compressed',
    name: 'Compressed',
    extensions:
      'ZIP RAR R0* R1* ARJ GZ SIT SITX SEA ACE BZ2 7Z TAR XZ ZST LZ LZMA LZ4 TGZ TBZ2 TXZ CAB ISO IMG VHD VHDX VMDK QCOW2 WIM ESD',
    saveDir: '',
    builtin: true,
  },
  {
    id: 'documents',
    name: 'Documents',
    extensions: 'DOC PDF PPT PPS DOCX PPTX XLS XLSX ODT ODS ODP CSV MD EPUB MOBI AZW3 DJVU',
    saveDir: '',
    builtin: true,
  },
  {
    id: 'music',
    name: 'Music',
    extensions: 'MP3 WAV WMA MPA RAM RA AAC AIF M4A TSA FLAC OPUS AIFF M4B',
    saveDir: '',
    builtin: true,
  },
  {
    id: 'programs',
    name: 'Programs',
    extensions:
      'EXE MSI MSIX MSIXBUNDLE APPX APPXBUNDLE APK APKS XAPK AAB IPA APPIMAGE DEB RPM FLATPAK SNAP DMG PKG RUN JAR',
    saveDir: '',
    builtin: true,
  },
  {
    id: 'video',
    name: 'Video',
    extensions:
      'AVI MPG MPE MPEG ASF WMV MOV QT RM MP4 FLV M4V WEBM OGV OGG MKV TS TSV M2TS MTS',
    saveDir: '',
    builtin: true,
  },
];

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

      {/* 接管规则可视化编辑 */}
      <SettingGroup title={t('downloader.rulesSectionTitle', 'Takeover Rules & Browser Filter')}>
        <Card>
          <SettingRow
            label={t('downloader.perBrowserToggle', 'Per-Browser Takeover')}
            description={t(
              'downloader.perBrowserToggleDesc',
              'Choose which browsers FuyuKit is allowed to intercept downloads from.',
            )}
          >
            <div style={{ display: 'flex', flexWrap: 'wrap', gap: '8px', justifyContent: 'flex-end' }}>
              {Array.from(
                new Set([
                  ...KNOWN_BROWSERS,
                  ...settings.browsers.map(([name]) => name),
                  ...(browserStatus?.seenBrowsers.map((b) => b.name) ?? []),
                ]),
              ).map((browserName) => {
                const entry = settings.browsers.find(([n]) => n === browserName);
                const enabled = entry ? entry[1] : true;
                return (
                  <button
                    key={browserName}
                    type="button"
                    onClick={() => {
                      const map = new Map<string, boolean>(
                        KNOWN_BROWSERS.map((n) => [n, true]),
                      );
                      for (const [n, v] of settings.browsers) {
                        map.set(n, v);
                      }
                      map.set(browserName, !enabled);
                      void patchSettings({ browsers: Array.from(map.entries()) });
                    }}
                    style={{
                      display: 'inline-flex',
                      alignItems: 'center',
                      gap: '6px',
                      padding: '5px 11px',
                      borderRadius: '999px',
                      border: enabled
                        ? '1px solid var(--nav-active-border)'
                        : '1px solid var(--card-border)',
                      background: enabled ? 'var(--nav-active-bg)' : 'var(--well-bg)',
                      color: enabled ? '#ffffff' : 'var(--text-secondary)',
                      fontSize: '0.84rem',
                      fontWeight: 600,
                      fontFamily: 'var(--font-sans)',
                      cursor: 'pointer',
                    }}
                  >
                    <Globe size={13} />
                    <span>{browserName}</span>
                  </button>
                );
              })}
            </div>
          </SettingRow>

          <SettingRow
            label={t('downloader.autoTypesLabel', 'File Extensions to Intercept')}
            description={t(
              'downloader.autoTypesDesc',
              'Space-separated uppercase extensions (e.g. EXE ZIP 7Z ISO MP4).',
            )}
          >
            <div style={{ display: 'flex', flexDirection: 'column', gap: '8px', width: '100%', maxWidth: '460px' }}>
              <textarea
                rows={3}
                value={settings.auto_types}
                onChange={(e) => setSettings({ ...settings, auto_types: e.target.value })}
                onBlur={(e) => void patchSettings({ auto_types: e.target.value.trim() })}
                style={{
                  width: '100%',
                  padding: '8px 10px',
                  borderRadius: '8px',
                  border: '1px solid var(--input-border)',
                  background: 'var(--input-bg)',
                  color: 'var(--text-primary)',
                  fontFamily: 'var(--font-mono)',
                  fontSize: '0.84rem',
                  fontWeight: 500,
                  lineHeight: 1.5,
                  resize: 'vertical',
                }}
              />
              <div style={{ display: 'flex', justifyContent: 'flex-end' }}>
                <Button
                  variant="secondary"
                  onClick={() => void patchSettings({ auto_types: DEFAULT_AUTO_TYPES_FALLBACK })}
                >
                  <RotateCcw size={13} />
                  <span>{t('downloader.resetDefaultRules', 'Reset Defaults')}</span>
                </Button>
              </div>
            </div>
          </SettingRow>

          <SettingRow
            label={t('downloader.excludedSitesLabel', 'Excluded Sites')}
            description={t(
              'downloader.excludedSitesDesc',
              'Space-separated domains or wildcards left to the browser (e.g. *.example.com).',
            )}
          >
            <div style={{ display: 'flex', flexDirection: 'column', gap: '8px', width: '100%', maxWidth: '460px' }}>
              <textarea
                rows={2}
                value={settings.excluded_sites}
                onChange={(e) => setSettings({ ...settings, excluded_sites: e.target.value })}
                onBlur={(e) => void patchSettings({ excluded_sites: e.target.value.trim() })}
                style={{
                  width: '100%',
                  padding: '8px 10px',
                  borderRadius: '8px',
                  border: '1px solid var(--input-border)',
                  background: 'var(--input-bg)',
                  color: 'var(--text-primary)',
                  fontFamily: 'var(--font-mono)',
                  fontSize: '0.84rem',
                  fontWeight: 500,
                  lineHeight: 1.5,
                  resize: 'vertical',
                }}
              />
              <div style={{ display: 'flex', justifyContent: 'flex-end' }}>
                <Button
                  variant="secondary"
                  onClick={() => void patchSettings({ excluded_sites: DEFAULT_EXCLUDED_SITES_FALLBACK })}
                >
                  <RotateCcw size={13} />
                  <span>{t('downloader.resetDefaultRules', 'Reset Defaults')}</span>
                </Button>
              </div>
            </div>
          </SettingRow>

          <SettingRow
            label={t('downloader.excludedAddressesLabel', 'Excluded URL Prefixes')}
            description={t(
              'downloader.excludedAddressesDesc',
              'One URL prefix per line; matching links will always be downloaded by the browser.',
            )}
          >
            <textarea
              rows={2}
              value={settings.excluded_addresses.join('\n')}
              onChange={(e) =>
                setSettings({
                  ...settings,
                  excluded_addresses: e.target.value.split(/\r?\n/),
                })
              }
              onBlur={(e) =>
                void patchSettings({
                  excluded_addresses: e.target.value
                    .split(/\r?\n/)
                    .map((s) => s.trim())
                    .filter(Boolean),
                })
              }
              placeholder="https://internal.example.com/private/"
              style={{
                width: '100%',
                maxWidth: '460px',
                padding: '8px 10px',
                borderRadius: '8px',
                border: '1px solid var(--input-border)',
                background: 'var(--input-bg)',
                color: 'var(--text-primary)',
                fontFamily: 'var(--font-mono)',
                fontSize: '0.84rem',
                fontWeight: 500,
                lineHeight: 1.5,
                resize: 'vertical',
              }}
            />
          </SettingRow>
        </Card>
      </SettingGroup>

      {/* 分类下载与目录记忆 (对齐 MDM / IDM) */}
      <SettingGroup title={t('downloader.categoriesSectionTitle', 'Category Download & Folder Memory')}>
        <Card>
          <SettingRow
            label={t('downloader.enableCategoryRouting', 'Auto-Route Save Folder by File Extension')}
            description={t(
              'downloader.enableCategoryRoutingDesc',
              'Automatically pick each category folder (Compressed, Documents, Programs, Video, Music, etc.) based on file extension.',
            )}
          >
            <Toggle
              id="downloader-category-routing"
              checked={settings.category_routing_enabled !== false}
              onChange={(checked) => void patchSettings({ category_routing_enabled: checked })}
            />
          </SettingRow>

          <SettingRow
            label={t('downloader.rememberDirByCategory', 'Remember Last Used Folder per Category / Extension')}
            description={t(
              'downloader.rememberDirByCategoryDesc',
              'When you pick a custom save folder in New Download or Browser Capture, automatically remember it for the same category or file extension next time.',
            )}
          >
            <Toggle
              id="downloader-remember-category-dir"
              checked={settings.remember_last_dir_by_category !== false}
              onChange={(checked) => void patchSettings({ remember_last_dir_by_category: checked })}
            />
          </SettingRow>

          <div style={{ display: 'flex', flexDirection: 'column', gap: '10px', marginTop: '12px' }}>
            {(settings.categories ?? DEFAULT_CATEGORIES_FALLBACK).map((cat, idx) => {
              let displayName = cat.name;
              if (cat.builtin) {
                switch (cat.id) {
                  case 'compressed':
                    displayName = t('downloader.category_compressed', cat.name);
                    break;
                  case 'documents':
                    displayName = t('downloader.category_documents', cat.name);
                    break;
                  case 'music':
                    displayName = t('downloader.category_music', cat.name);
                    break;
                  case 'programs':
                    displayName = t('downloader.category_programs', cat.name);
                    break;
                  case 'video':
                    displayName = t('downloader.category_video', cat.name);
                    break;
                }
              }
              const fallbackPlaceholder = `${settings.default_save_dir}\\${cat.name}`;
              return (
                <div
                  key={cat.id}
                  style={{
                    display: 'flex',
                    flexDirection: 'column',
                    gap: '8px',
                    padding: '12px 14px',
                    borderRadius: '12px',
                    border: '1px solid var(--card-border)',
                    background: 'var(--well-bg)',
                  }}
                >
                  <div
                    style={{
                      display: 'flex',
                      alignItems: 'center',
                      justifyContent: 'space-between',
                      gap: '10px',
                      flexWrap: 'wrap',
                    }}
                  >
                    {cat.builtin ? (
                      <span style={{ fontSize: '0.9rem', fontWeight: 650 }}>{displayName}</span>
                    ) : (
                      <input
                        type="text"
                        value={cat.name}
                        onChange={(e) => {
                          const next = [...(settings.categories ?? DEFAULT_CATEGORIES_FALLBACK)];
                          next[idx] = { ...cat, name: e.target.value };
                          setSettings({ ...settings, categories: next });
                        }}
                        onBlur={() => void patchSettings({ categories: settings.categories })}
                        placeholder={t('downloader.customCategoryName', 'Category Name')}
                        style={{
                          width: '180px',
                          padding: '5px 9px',
                          borderRadius: '8px',
                          border: '1px solid var(--input-border)',
                          background: 'var(--input-bg)',
                          color: 'var(--text-primary)',
                          fontSize: '0.86rem',
                          fontWeight: 600,
                        }}
                      />
                    )}
                    <div style={{ display: 'flex', alignItems: 'center', gap: '6px', flex: 1, justifyContent: 'flex-end', minWidth: '240px' }}>
                      <input
                        type="text"
                        value={cat.saveDir}
                        placeholder={fallbackPlaceholder}
                        onChange={(e) => {
                          const next = [...(settings.categories ?? DEFAULT_CATEGORIES_FALLBACK)];
                          next[idx] = { ...cat, saveDir: e.target.value };
                          setSettings({ ...settings, categories: next });
                        }}
                        onBlur={() => void patchSettings({ categories: settings.categories })}
                        style={{
                          flex: 1,
                          minWidth: '160px',
                          maxWidth: '300px',
                          padding: '5px 9px',
                          borderRadius: '8px',
                          border: '1px solid var(--input-border)',
                          background: 'var(--input-bg)',
                          color: 'var(--text-primary)',
                          fontFamily: 'var(--font-mono)',
                          fontSize: '0.84rem',
                          fontWeight: 500,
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
                              const next = [...(settings.categories ?? DEFAULT_CATEGORIES_FALLBACK)];
                              next[idx] = { ...cat, saveDir: res.path };
                              void patchSettings({ categories: next });
                            }
                          });
                        }}
                      >
                        <FolderOpen size={13} />
                        <span>{t('downloader.browseFolder', 'Browse')}</span>
                      </Button>
                      {!cat.builtin && (
                        <Button
                          variant="secondary"
                          onClick={() => {
                            const next = (settings.categories ?? DEFAULT_CATEGORIES_FALLBACK).filter(
                              (c) => c.id !== cat.id,
                            );
                            void patchSettings({ categories: next });
                          }}
                        >
                          <Trash2 size={13} />
                        </Button>
                      )}
                    </div>
                  </div>
                  <input
                    type="text"
                    value={cat.extensions}
                    onChange={(e) => {
                      const next = [...(settings.categories ?? DEFAULT_CATEGORIES_FALLBACK)];
                      next[idx] = { ...cat, extensions: e.target.value };
                      setSettings({ ...settings, categories: next });
                    }}
                    onBlur={() => void patchSettings({ categories: settings.categories })}
                    placeholder="ZIP RAR 7Z ..."
                    style={{
                      width: '100%',
                      padding: '6px 9px',
                      borderRadius: '8px',
                      border: '1px solid var(--input-border)',
                      background: 'var(--input-bg)',
                      color: 'var(--text-primary)',
                      fontFamily: 'var(--font-mono)',
                      fontSize: '0.83rem',
                      fontWeight: 500,
                    }}
                  />
                </div>
              );
            })}

            <div style={{ display: 'flex', justifyContent: 'space-between', alignItems: 'center', gap: '8px', flexWrap: 'wrap', marginTop: '4px' }}>
              <Button
                variant="secondary"
                onClick={() => {
                  const list = [...(settings.categories ?? DEFAULT_CATEGORIES_FALLBACK)];
                  const id = `custom_${Date.now()}`;
                  list.push({
                    id,
                    name: t('downloader.newCategoryDefaultName', 'Custom'),
                    extensions: '',
                    saveDir: '',
                    builtin: false,
                  });
                  void patchSettings({ categories: list });
                }}
              >
                <Plus size={14} />
                <span>{t('downloader.addCategory', 'Add Category')}</span>
              </Button>
              <Button
                variant="secondary"
                onClick={() =>
                  void patchSettings({
                    categories: DEFAULT_CATEGORIES_FALLBACK,
                    extension_dir_memory: {},
                  })
                }
              >
                <RotateCcw size={13} />
                <span>{t('downloader.resetDefaultCategories', 'Reset Default Categories')}</span>
              </Button>
            </div>
          </div>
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
