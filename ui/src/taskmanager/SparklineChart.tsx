/* ─────────────────────────────────────────────────────────────────────────────
 * taskmanager/SparklineChart.tsx — 零回流高精 DPI 液态玻璃平滑性能曲线组件
 * 支持固定高度或 fillContainer 自适应父容器高度（随窗口拉伸丝滑铺满）
 * ───────────────────────────────────────────────────────────────────────────── */

import { memo, useEffect, useRef, useState, type FC } from 'react';

export interface SparklineChartProps {
  values: number[];
  secondaryValues?: number[];
  maxValue?: number;
  height?: number;
  fillContainer?: boolean;
  colorVar?: string;
  secondaryColorVar?: string;
  showGrid?: boolean;
  className?: string;
}

let cachedThemeSig = '';
const colorCache = new Map<string, string>();

function resolveCssColorCached(tokenOrColor: string): string {
  if (!tokenOrColor.startsWith('var(')) return tokenOrColor;
  const root = document.documentElement;
  const sig = `${root.getAttribute('data-theme') || ''}|${root.getAttribute('data-accent') || ''}`;
  if (sig !== cachedThemeSig) {
    cachedThemeSig = sig;
    colorCache.clear();
  }
  const hit = colorCache.get(tokenOrColor);
  if (hit) return hit;

  const inner = tokenOrColor.slice(4, -1).trim();
  const resolved = getComputedStyle(root).getPropertyValue(inner).trim() || '#0a84ff';
  colorCache.set(tokenOrColor, resolved);
  return resolved;
}

export const SparklineChart: FC<SparklineChartProps> = memo(({
  values,
  secondaryValues,
  maxValue = 100,
  height = 120,
  fillContainer = false,
  colorVar = 'var(--primary)',
  secondaryColorVar = 'var(--info)',
  showGrid = true,
  className = '',
}) => {
  const canvasRef = useRef<HTMLCanvasElement | null>(null);
  const [boxSize, setBoxSize] = useState<{ w: number; h: number }>({ w: 200, h: height });

  useEffect(() => {
    const canvas = canvasRef.current;
    if (!canvas) return;
    const syncSize = () => {
      const w = Math.max(40, Math.round(canvas.clientWidth || 200));
      const h = fillContainer ? Math.max(80, Math.round(canvas.clientHeight || height)) : height;
      setBoxSize((prev) => (prev.w === w && prev.h === h ? prev : { w, h }));
    };
    syncSize();

    if (typeof ResizeObserver === 'undefined') return;
    const ro = new ResizeObserver(() => syncSize());
    ro.observe(canvas);
    return () => ro.disconnect();
  }, [fillContainer, height]);

  useEffect(() => {
    const canvas = canvasRef.current;
    if (!canvas) return;
    const ctx = canvas.getContext('2d');
    if (!ctx) return;

    const dpr = Math.max(1, window.devicePixelRatio || 1);
    const cssW = Math.max(40, boxSize.w);
    const cssH = Math.max(24, fillContainer ? boxSize.h : height);

    const targetW = Math.round(cssW * dpr);
    const targetH = Math.round(cssH * dpr);
    if (canvas.width !== targetW || canvas.height !== targetH) {
      canvas.width = targetW;
      canvas.height = targetH;
    }

    ctx.save();
    ctx.scale(dpr, dpr);
    ctx.clearRect(0, 0, cssW, cssH);

    const primaryColor = resolveCssColorCached(colorVar);
    const secondaryColor = resolveCssColorCached(secondaryColorVar);
    const gridColor = resolveCssColorCached('var(--hairline)');

    if (showGrid) {
      ctx.strokeStyle = gridColor;
      ctx.lineWidth = 1;
      ctx.beginPath();
      // Horizontal grid lines (4 intervals)
      for (let i = 1; i <= 3; i += 1) {
        const y = Math.round((cssH / 4) * i) + 0.5;
        ctx.moveTo(0, y);
        ctx.lineTo(cssW, y);
      }
      // Subtle vertical time-axis grid lines (6 intervals = 10s each)
      if (cssH >= 120) {
        for (let i = 1; i <= 5; i += 1) {
          const x = Math.round((cssW / 6) * i) + 0.5;
          ctx.moveTo(x, 0);
          ctx.lineTo(x, cssH);
        }
      }
      ctx.stroke();
    }

    const drawSeries = (series: number[], strokeColor: string, fillAlpha: number, dashed = false) => {
      if (series.length < 2) return;
      const safeMax = maxValue > 0 ? maxValue : 100;
      const stepX = cssW / Math.max(1, series.length - 1);
      const padTop = 6;
      const padBottom = 4;
      const usableH = Math.max(8, cssH - padTop - padBottom);

      const pts = series.map((v, i) => {
        const clamped = Math.max(0, Math.min(safeMax, Number.isFinite(v) ? v : 0));
        return {
          x: i * stepX,
          y: padTop + usableH * (1 - clamped / safeMax),
        };
      });

      ctx.save();
      ctx.beginPath();
      ctx.moveTo(pts[0].x, pts[0].y);
      for (let i = 0; i < pts.length - 1; i += 1) {
        const curr = pts[i];
        const next = pts[i + 1];
        const midX = (curr.x + next.x) * 0.5;
        ctx.quadraticCurveTo(curr.x, curr.y, midX, (curr.y + next.y) * 0.5);
      }
      const last = pts[pts.length - 1];
      ctx.lineTo(last.x, last.y);

      if (dashed) {
        ctx.setLineDash([5, 3]);
      }
      ctx.strokeStyle = strokeColor;
      ctx.lineWidth = 2;
      ctx.lineJoin = 'round';
      ctx.lineCap = 'round';
      ctx.stroke();

      if (fillAlpha > 0) {
        ctx.setLineDash([]);
        ctx.lineTo(last.x, cssH);
        ctx.lineTo(pts[0].x, cssH);
        ctx.closePath();
        const grad = ctx.createLinearGradient(0, 0, 0, cssH);
        grad.addColorStop(0, strokeColor);
        grad.addColorStop(1, 'transparent');
        ctx.globalAlpha = fillAlpha;
        ctx.fillStyle = grad;
        ctx.fill();
      }
      ctx.restore();
    };

    if (secondaryValues && secondaryValues.length >= 2) {
      drawSeries(secondaryValues, secondaryColor, 0.10, true);
    }
    drawSeries(values, primaryColor, 0.22, false);

    ctx.restore();
  }, [values, secondaryValues, maxValue, height, fillContainer, boxSize, colorVar, secondaryColorVar, showGrid]);

  return (
    <canvas
      ref={canvasRef}
      className={className}
      style={{
        width: '100%',
        height: fillContainer ? '100%' : `${height}px`,
        display: 'block',
      }}
      aria-hidden="true"
    />
  );
});

SparklineChart.displayName = 'SparklineChart';
