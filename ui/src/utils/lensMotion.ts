/* ─────────────────────────────────────────────────────────────────────────────
 * lensMotion.ts — 受 Lens (ruiqichenbiec/design-systems, MIT) 启发的零依赖液态光学动效引擎
 *
 * 核心特性:
 * 1. 有界时间步阻尼弹簧 (Spring) + 面积守恒果冻变形矩阵 (jellyMatrix):
 *    按住交互控件时产生轻微抬起与顺着指针方向的果冻拉伸，松手按弹簧自然回弹停止；
 *    静止态自动停止 requestAnimationFrame，确保 0% 空载 CPU/GPU 占用。
 * 2. 方向性镜面反光追踪 (--lens-mx / --lens-my):
 *    在玻璃卡片与晶体控件上移动指针时，边缘高光随视线/光标角度自然流转。
 * 3. 「选中，是一束光」流光触发 (data-lens-beam):
 *    切换激活态时在玻璃边缘触发 1.05s 锥形流光扫过，完成后自动清理。
 * ───────────────────────────────────────────────────────────────────────────── */

const clamp = (value: number, min: number, max: number): number =>
  Math.max(min, Math.min(max, value));

class Spring {
  value: number;
  velocity = 0;
  target: number;

  constructor(value = 0) {
    this.value = value;
    this.target = value;
  }

  step(dt: number, stiffness = 260, damping = 18): number {
    let remaining = Math.min(Math.max(dt, 0), 0.08);
    while (remaining > 0) {
      const h = Math.min(remaining, 1 / 180);
      this.velocity += ((this.target - this.value) * stiffness - this.velocity * damping) * h;
      this.value += this.velocity * h;
      remaining -= h;
    }
    if (Math.abs(this.velocity) < 0.025 && Math.abs(this.target - this.value) < 0.004) {
      this.value = this.target;
      this.velocity = 0;
    }
    return this.value;
  }

  get moving(): boolean {
    return Math.abs(this.velocity) > 0.025 || Math.abs(this.target - this.value) > 0.004;
  }
}

/** 面积守恒果冻形变矩阵：沿运动方向拉伸，垂直方向压缩，叠加按压抬起系数 */
function jellyMatrix(stretch: number, angle: number, lift = 1): [number, number, number, number] {
  const along = 1 + clamp(stretch, -0.16, 0.24);
  const across = 1 / along;
  const c = Math.cos(angle);
  const s = Math.sin(angle);
  return [
    (along * c * c + across * s * s) * lift,
    (along - across) * c * s * lift,
    (along - across) * c * s * lift,
    (along * s * s + across * c * c) * lift,
  ];
}

interface JellyBody {
  el: HTMLElement;
  x: Spring;
  y: Spring;
  press: Spring;
  stretch: Spring;
  angle: number;
  held: boolean;
}

const JELLY_SELECTOR = [
  '.sidebar__item',
  '.uikit-btn',
  '.uikit-toggle',
  '.uikit-select-trigger',
  '.general-segmented__btn',
  '.general-fm__seg-btn',
  '.general-theme-card',
  '.general-accent-btn',
  '.titlebar__pill-btn',
  '.plugins-page__filter-pill',
  '.activity-range-switch__btn',
  '.tm-seg-btn',
  '.tm-action-btn',
  '.tm-perf-item',
  '.tray-quick-tile',
  '.tray-pill',
  '.tray-footer-btn',
  '.tray-header__admin-pill',
].join(',');

const SPECULAR_SELECTOR = '.uikit-card, .plugins-domain-card, .history-card, .about-showcase-card, .about-story-card, .about-portal-card, .about-tech-details, .sidebar__item--active, .uikit-btn--secondary, .uikit-btn--primary, .tm-spark-card, .tm-perf-item, .tm-action-btn, .tray-quick-tile, .tray-pill--active';

const BEAM_SELECTOR = [
  '.sidebar__item',
  '.general-segmented__btn',
  '.general-fm__seg-btn',
  '.general-theme-card',
  '.uikit-btn--primary',
  '.uikit-btn--secondary',
  '.plugins-page__filter-pill',
  '.activity-range-switch__btn',
  '.tm-seg-btn',
  '.tm-action-btn',
  '.tm-perf-item',
  '.tray-quick-tile',
  '.tray-pill',
].join(',');

export function initLensMotion(): () => void {
  if (typeof window === 'undefined' || typeof document === 'undefined') {
    return () => {};
  }

  const reducedMotionQuery = typeof window.matchMedia === 'function'
    ? window.matchMedia('(prefers-reduced-motion: reduce)')
    : null;
  let reduced = Boolean(reducedMotionQuery?.matches);
  const onReducedChange = (e: MediaQueryListEvent) => {
    reduced = e.matches;
  };
  reducedMotionQuery?.addEventListener?.('change', onReducedChange);

  const bodies = new Map<HTMLElement, JellyBody>();
  const beamTimers = new WeakMap<HTMLElement, number>();
  let activeGesture: {
    body: JellyBody;
    pointerId: number;
    startX: number;
    startY: number;
  } | null = null;
  let rafId = 0;
  let lastTs = 0;
  let destroyed = false;

  const ensureBody = (el: HTMLElement): JellyBody => {
    let body = bodies.get(el);
    if (!body) {
      body = {
        el,
        x: new Spring(0),
        y: new Spring(0),
        press: new Spring(0),
        stretch: new Spring(0),
        angle: 0,
        held: false,
      };
      bodies.set(el, body);
      el.dataset.lensJelly = 'true';
    }
    return body;
  };

  const wake = () => {
    if (!rafId && !destroyed) {
      rafId = window.requestAnimationFrame(tick);
    }
  };

  const tick = (now: number) => {
    rafId = 0;
    const dt = lastTs ? Math.min((now - lastTs) / 1000, 0.05) : 1 / 60;
    lastTs = now;

    const intensity = reduced ? 0.25 : 1.0;
    let anyMoving = false;

    for (const [el, b] of bodies) {
      if (!el.isConnected) {
        bodies.delete(el);
        continue;
      }

      const damping = reduced ? 32 : b.held ? 15 : 10.5;
      b.x.step(dt, 280, damping);
      b.y.step(dt, 280, damping);
      b.press.step(dt, 340, reduced ? 30 : 12.5);

      const speed = Math.hypot(b.x.velocity, b.y.velocity);
      if (speed > 10) {
        b.angle = Math.atan2(b.y.velocity, b.x.velocity);
      }
      b.stretch.target = Math.min(speed / 1050, 0.2) * intensity;
      b.stretch.step(dt, 240, reduced ? 28 : 10);

      const pressure = clamp(b.press.value, -0.35, 1.35);
      // 鲜明 Q 弹的液态透镜按压抬起与果冻阻尼回弹
      const lift = 1 + pressure * intensity * 0.048;
      const [a, bVal, c, d] = jellyMatrix(b.stretch.value, b.angle, lift);

      const isMoving = b.held || b.x.moving || b.y.moving || b.press.moving || b.stretch.moving;
      if (isMoving) {
        el.style.setProperty(
          '--lens-matrix',
          `matrix(${a.toFixed(5)},${bVal.toFixed(5)},${c.toFixed(5)},${d.toFixed(5)},${b.x.value.toFixed(2)},${b.y.value.toFixed(2)})`,
        );
        anyMoving = true;
      } else {
        el.style.removeProperty('--lens-matrix');
        delete el.dataset.lensJelly;
        bodies.delete(el);
      }
    }

    if (anyMoving) {
      wake();
    } else {
      lastTs = 0;
    }
  };

  const triggerBeam = (el: HTMLElement) => {
    if (reduced) return;
    const prev = beamTimers.get(el);
    if (prev) window.clearTimeout(prev);
    delete el.dataset.lensBeam;
    // 强制重排以重新触发单次边缘流光
    void el.offsetWidth;
    el.dataset.lensBeam = 'true';
    const timer = window.setTimeout(() => {
      delete el.dataset.lensBeam;
      beamTimers.delete(el);
    }, 1100);
    beamTimers.set(el, timer);
  };

  const onPointerDown = (e: PointerEvent) => {
    if (e.button !== 0 || !e.isPrimary) return;
    const target = e.target as HTMLElement | null;
    const el = target?.closest(JELLY_SELECTOR) as HTMLElement | null;
    if (!el || (el as HTMLButtonElement).disabled || el.getAttribute('aria-disabled') === 'true') {
      return;
    }

    const body = ensureBody(el);
    body.held = true;
    body.press.target = 1;
    // 给予鲜明的初始果冻触压脉冲（即使轻点不拖动也有清晰 Q 弹反馈）
    body.press.velocity = clamp(body.press.velocity + 3.6, -6, 6);
    body.angle = 0;
    body.stretch.velocity = clamp(body.stretch.velocity - 0.55, -1.6, 1.6);
    activeGesture = {
      body,
      pointerId: e.pointerId,
      startX: e.clientX,
      startY: e.clientY,
    };
    wake();
  };

  const onPointerMove = (e: PointerEvent) => {
    // 1. 更新当前按住控件的果冻微跟随位移
    if (activeGesture && activeGesture.pointerId === e.pointerId) {
      const dx = e.clientX - activeGesture.startX;
      const dy = e.clientY - activeGesture.startY;
      activeGesture.body.x.target = clamp(dx * 0.24, -10, 10);
      activeGesture.body.y.target = clamp(dy * 0.24, -8, 8);
      wake();
    }

    // 2. 方向性镜面边缘反光追踪 (仅在指针移动时写入 CSS 变量，零额外动画循环)
    if (reduced) return;
    const target = e.target as HTMLElement | null;
    const card = target?.closest(SPECULAR_SELECTOR) as HTMLElement | null;
    if (card) {
      const rect = card.getBoundingClientRect();
      if (rect.width > 0 && rect.height > 0) {
        const mx = ((e.clientX - rect.left) / rect.width) * 100;
        const my = ((e.clientY - rect.top) / rect.height) * 100;
        card.style.setProperty('--lens-mx', `${mx.toFixed(1)}%`);
        card.style.setProperty('--lens-my', `${my.toFixed(1)}%`);
      }
    }
  };

  const releaseGesture = (pointerId?: number) => {
    if (!activeGesture) return;
    if (pointerId !== undefined && activeGesture.pointerId !== pointerId) return;
    const { body } = activeGesture;
    activeGesture = null;
    body.held = false;
    body.press.target = 0;
    body.x.target = 0;
    body.y.target = 0;
    // 松手鲜明反向果冻回弹冲量
    body.press.velocity = clamp(body.press.velocity - 2.4, -6, 6);
    body.stretch.velocity = clamp(body.stretch.velocity + 0.78, -1.8, 1.8);
    wake();
  };

  const onPointerUp = (e: PointerEvent) => releaseGesture(e.pointerId);
  const onPointerCancel = (e: PointerEvent) => releaseGesture(e.pointerId);
  const onWindowBlur = () => releaseGesture();

  const onClick = (e: MouseEvent) => {
    const target = e.target as HTMLElement | null;
    const el = target?.closest(BEAM_SELECTOR) as HTMLElement | null;
    if (!el || (el as HTMLButtonElement).disabled) return;
    triggerBeam(el);
  };

  document.addEventListener('pointerdown', onPointerDown, { passive: true });
  window.addEventListener('pointermove', onPointerMove, { passive: true });
  window.addEventListener('pointerup', onPointerUp, { passive: true });
  window.addEventListener('pointercancel', onPointerCancel, { passive: true });
  window.addEventListener('blur', onWindowBlur);
  document.addEventListener('click', onClick, { passive: true });

  return () => {
    destroyed = true;
    if (rafId) window.cancelAnimationFrame(rafId);
    reducedMotionQuery?.removeEventListener?.('change', onReducedChange);
    document.removeEventListener('pointerdown', onPointerDown);
    window.removeEventListener('pointermove', onPointerMove);
    window.removeEventListener('pointerup', onPointerUp);
    window.removeEventListener('pointercancel', onPointerCancel);
    window.removeEventListener('blur', onWindowBlur);
    document.removeEventListener('click', onClick);
    for (const el of bodies.keys()) {
      el.style.removeProperty('--lens-matrix');
      delete el.dataset.lensJelly;
    }
    bodies.clear();
  };
}
