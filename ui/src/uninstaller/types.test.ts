import { describe, expect, it } from 'vitest';
import {
  buildAppAcronym,
  compareApps,
  filterApps,
  formatBytes,
  getFullRegistryDisplayPath,
  groupLeftovers,
  type InstalledAppItem,
  type LeftoverItem,
} from './types';

function makeApp(overrides: Partial<InstalledAppItem> = {}): InstalledAppItem {
  return {
    id: 'win32:HKLM:64:Demo',
    source: 'win32',
    name: 'Demo Studio',
    publisher: 'Acme Corp',
    version: '2.1.0',
    installDate: '2026-05-01',
    estimatedSizeBytes: 1024 * 1024 * 10,
    sizeComputed: false,
    arch: 'x64',
    installLocation: 'C:\\Program Files\\Demo Studio',
    displayIcon: '',
    uninstallString: '"C:\\Program Files\\Demo Studio\\uninstall.exe"',
    quietUninstallString: '',
    urlInfoAbout: '',
    helpLink: '',
    registryHive: 'HKLM',
    registryView: '64',
    registryKeyPath: 'SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\Uninstall\\Demo',
    registrySubkey: 'Demo',
    packageFullName: '',
    packageFamilyName: '',
    isSystemComponent: false,
    isUpdate: false,
    isOrphaned: false,
    canQuietUninstall: false,
    isNonRemovable: false,
    requiresAdmin: true,
    ...overrides,
  };
}

describe('uninstaller/types', () => {
  it('formats byte sizes cleanly and handles empty values', () => {
    expect(formatBytes(0)).toBe('—');
    expect(formatBytes(512)).toBe('512 B');
    expect(formatBytes(2048)).toBe('2.0 KB');
    expect(formatBytes(10 * 1024 * 1024)).toBe('10.0 MB');
    expect(formatBytes(2.5 * 1024 * 1024 * 1024)).toBe('2.5 GB');
  });

  it('builds ASCII initials acronym', () => {
    expect(buildAppAcronym('Visual Studio Code')).toBe('vsc');
    expect(buildAppAcronym('7-Zip 24.09')).toBe('7z20');
  });

  it('filters by source, substring, publisher, and acronym', () => {
    const apps = [
      makeApp({ id: '1', name: 'Visual Studio Code', publisher: 'Microsoft', source: 'win32' }),
      makeApp({ id: '2', name: 'Windows Terminal', publisher: 'Microsoft', source: 'msix' }),
      makeApp({ id: '3', name: '7-Zip', publisher: 'Igor Pavlov', source: 'win32' }),
    ];
    expect(filterApps(apps, 'win32', '').map((a) => a.id)).toEqual(['1', '3']);
    expect(filterApps(apps, 'msix', '').map((a) => a.id)).toEqual(['2']);
    expect(filterApps(apps, 'all', 'vsc').map((a) => a.id)).toEqual(['1']);
    expect(filterApps(apps, 'all', 'pavlov').map((a) => a.id)).toEqual(['3']);
  });

  it('sorts numerically by size and naturally by version', () => {
    const a = makeApp({ id: 'a', name: 'Alpha', estimatedSizeBytes: 100, version: '2.0.0' });
    const b = makeApp({ id: 'b', name: 'Beta', estimatedSizeBytes: 500, version: '10.0.0' });
    expect(compareApps(a, b, 'size', false)).toBeLessThan(0);
    expect(compareApps(a, b, 'size', true)).toBeGreaterThan(0);
    expect(compareApps(a, b, 'version', false)).toBeLessThan(0);
  });

  it('orders same-day apps by exact installTimestamp and keeps ties A-Z', () => {
    const arke = makeApp({
      id: 'arke',
      name: 'Arke',
      installDate: '2026-12-20',
      installTimestamp: Date.parse('2026-12-20T18:44:07+08:00'),
    });
    const mineru = makeApp({
      id: 'mineru',
      name: 'MinerU',
      installDate: '2026-12-20',
      installTimestamp: Date.parse('2026-12-20T18:31:18+08:00'),
    });
    const freefall = makeApp({
      id: 'freefall',
      name: 'Freefall',
      installDate: '2026-12-20',
      installTimestamp: Date.parse('2026-12-20T19:44:30+08:00'),
    });
    const sorted = [mineru, arke, freefall].sort((x, y) => compareApps(x, y, 'installDate', true));
    expect(sorted.map((x) => x.id)).toEqual(['freefall', 'arke', 'mineru']);

    // True ties stay A-Z even when sorting descending
    const alpha = makeApp({ id: 'a', name: 'Alpha', installDate: '2026-12-19', installTimestamp: 0 });
    const zeta = makeApp({ id: 'z', name: 'Zeta', installDate: '2026-12-19', installTimestamp: 0 });
    expect([zeta, alpha].sort((x, y) => compareApps(x, y, 'installDate', true)).map((x) => x.id)).toEqual([
      'a',
      'z',
    ]);
  });

  it('groups leftovers in logical priority order and sums sizes', () => {
    const items: LeftoverItem[] = [
      {
        id: 'r1',
        kind: 'reg_key',
        category: 'registry',
        path: 'HKCU\\Software\\Demo',
        valueName: '',
        registryView: '64',
        sizeBytes: 0,
        confidence: 'high',
        reason: 'exact_name_match',
        defaultSelected: true,
        requiresAdmin: false,
      },
      {
        id: 'd1',
        kind: 'dir',
        category: 'install_dir',
        path: 'C:\\Program Files\\Demo',
        valueName: '',
        registryView: '',
        sizeBytes: 4096,
        confidence: 'high',
        reason: 'exact_install_location',
        defaultSelected: true,
        requiresAdmin: true,
      },
    ];
    const groups = groupLeftovers(items);
    expect(groups.map((g) => g.category)).toEqual(['install_dir', 'registry']);
    expect(groups[0].totalBytes).toBe(4096);
  });

  it('builds full registry display path for Win32 apps only', () => {
    expect(getFullRegistryDisplayPath(makeApp())).toBe(
      'HKLM\\SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\Uninstall\\Demo',
    );
    expect(getFullRegistryDisplayPath(makeApp({ source: 'msix' }))).toBe('');
  });
});
