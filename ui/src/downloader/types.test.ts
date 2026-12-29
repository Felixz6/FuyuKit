import { describe, expect, it } from 'vitest';
import { isTrackableInstallerFile } from './types';

describe('isTrackableInstallerFile', () => {
  it('accepts .exe and .msi installer filenames and paths case-insensitively', () => {
    expect(isTrackableInstallerFile('Setup.exe')).toBe(true);
    expect(isTrackableInstallerFile('D:\\Downloads\\AppInstaller.MSI')).toBe(true);
    expect(isTrackableInstallerFile('tool-1.2.3-x64.Exe ')).toBe(true);
  });

  it('rejects unsupported archive, store package, and empty inputs', () => {
    expect(isTrackableInstallerFile('app.msix')).toBe(false);
    expect(isTrackableInstallerFile('app.appx')).toBe(false);
    expect(isTrackableInstallerFile('portable.zip')).toBe(false);
    expect(isTrackableInstallerFile('setup.exe.part')).toBe(false);
    expect(isTrackableInstallerFile('')).toBe(false);
    expect(isTrackableInstallerFile(undefined)).toBe(false);
  });
});
