import { describe, expect, it } from 'vitest';
import {
  buildAppGroups,
  buildProcessTreeRows,
  compareProcesses,
  formatBytes,
  formatRate,
  formatUptime,
  type TaskProcessEntry,
} from './types';

function makeProc(partial: Partial<TaskProcessEntry> & { pid: number; name: string }): TaskProcessEntry {
  return {
    parentPid: 0,
    displayName: partial.name.replace(/\.exe$/i, ''),
    exePath: '',
    windowTitle: '',
    category: 'background',
    priority: 'normal',
    risk: 'normal',
    cpuPercent: 0,
    workingSetBytes: 0,
    privateBytes: 0,
    ioReadBytesPerSec: 0,
    ioWriteBytesPerSec: 0,
    threadCount: 1,
    handleCount: 10,
    hasWindow: false,
    efficiencyMode: false,
    ...partial,
  };
}

describe('taskmanager/types utilities', () => {
  it('formats bytes and transfer rates cleanly', () => {
    expect(formatBytes(0)).toBe('0 B');
    expect(formatBytes(512)).toBe('512 B');
    expect(formatBytes(1536)).toBe('1.50 KB');
    expect(formatBytes(256 * 1024 * 1024)).toBe('256 MB');
    expect(formatRate(0)).toBe('0 B/s');
    expect(formatRate(2048)).toBe('2.00 KB/s');
  });

  it('formats system uptime with and without days', () => {
    expect(formatUptime(3661)).toBe('01:01:01');
    expect(formatUptime(86400 * 2 + 7205)).toBe('2d 02:00:05');
  });

  it('builds hierarchical process tree and respects collapsed nodes', () => {
    const procs = [
      makeProc({ pid: 10, parentPid: 1, name: 'code.exe', cpuPercent: 12 }),
      makeProc({ pid: 20, parentPid: 10, name: 'node.exe', cpuPercent: 25 }),
      makeProc({ pid: 30, parentPid: 20, name: 'worker.exe', cpuPercent: 5 }),
      makeProc({ pid: 40, parentPid: 1, name: 'chrome.exe', cpuPercent: 30 }),
    ];

    const expanded = buildProcessTreeRows(procs, 'cpu', true, new Set());
    expect(expanded.map((r) => [r.process.pid, r.depth, r.hasChildren])).toEqual([
      [40, 0, false],
      [10, 0, true],
      [20, 1, true],
      [30, 2, false],
    ]);

    const collapsed = buildProcessTreeRows(procs, 'cpu', true, new Set([10]));
    expect(collapsed.map((r) => r.process.pid)).toEqual([40, 10]);

    const cycleProcs = [
      makeProc({ pid: 100, parentPid: 200, name: 'a.exe', cpuPercent: 5 }),
      makeProc({ pid: 200, parentPid: 100, name: 'b.exe', cpuPercent: 10 }),
    ];
    expect(buildProcessTreeRows(cycleProcs, 'cpu', true, new Set()).map((r) => r.process.pid)).toEqual([100, 200]);
  });

  it('sorts processes deterministically by disk throughput', () => {
    const a = makeProc({ pid: 1, name: 'a.exe', ioReadBytesPerSec: 100, ioWriteBytesPerSec: 200 });
    const b = makeProc({ pid: 2, name: 'b.exe', ioReadBytesPerSec: 500, ioWriteBytesPerSec: 0 });
    expect(compareProcesses(a, b, 'disk', true)).toBeGreaterThan(0);
    expect(compareProcesses(a, b, 'disk', false)).toBeLessThan(0);
  });

  it('groups duplicate executables, promotes app category, and aggregates metrics', () => {
    const procs = [
      makeProc({ pid: 10, name: 'chrome.exe', exePath: 'C:\\Chrome\\chrome.exe', category: 'background', cpuPercent: 1.5, workingSetBytes: 100, priority: 'idle' }),
      makeProc({ pid: 11, name: 'chrome.exe', exePath: 'c:/chrome/chrome.exe', category: 'app', windowTitle: 'Docs', cpuPercent: 0.5, workingSetBytes: 250, priority: 'normal' }),
      makeProc({ pid: 20, name: 'helper.exe', exePath: 'C:\\Helper\\helper.exe', category: 'background', cpuPercent: 4.0, workingSetBytes: 50, priority: 'normal' }),
    ];

    const groups = buildAppGroups(procs, 'memory', true);
    expect(groups).toHaveLength(2);
    expect(groups[0].displayName).toBe('chrome');
    expect(groups[0].category).toBe('app');
    expect(groups[0].primary.pid).toBe(11);
    expect(groups[0].members.map((m) => m.pid)).toEqual([11, 10]);
    expect(groups[0].totalCpuPercent).toBeCloseTo(2.0);
    expect(groups[0].totalWorkingSetBytes).toBe(350);
    expect(groups[0].uniformPriority).toBeNull();
    expect(groups[1].uniformPriority).toBe('normal');
  });
});
