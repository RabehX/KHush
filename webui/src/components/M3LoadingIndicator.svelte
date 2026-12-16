<!-- SPDX-License-Identifier: GPL-3.0-or-later -->
<script module>
  const N = 24;
  const CX = 24;
  const CY = 24;
  const BASE_R = 16.5;
  const COS = new Float32Array(N);
  const SIN = new Float32Array(N);
  const R_BUF = new Float32Array(N);
  const X_BUF = new Float32Array(N);
  const Y_BUF = new Float32Array(N);

  for (let i = 0; i < N; i++) {
    const a = (i / N) * Math.PI * 2;
    COS[i] = Math.cos(a);
    SIN[i] = Math.sin(a);
  }

  function samplePolar(fn) {
    const out = new Float32Array(N);
    for (let i = 0; i < N; i++) out[i] = fn((i / N) * Math.PI * 2) * BASE_R;
    return out;
  }

  function polyRadius(a, sides, roundness) {
    const step = (Math.PI * 2) / sides;
    const local = ((a % step) + step) % step - step / 2;
    return (1 - roundness) * (Math.cos(step / 2) / Math.cos(local)) + roundness;
  }

  const SHAPES = [
    samplePolar((a) => 0.89 + 0.13 * Math.cos(10 * a)),
    samplePolar((a) => 0.91 + 0.105 * Math.cos(9 * a)),
    samplePolar((a) => 0.96 * polyRadius(a - Math.PI / 2, 5, 0.42)),
    samplePolar((a) => 1 / Math.hypot(Math.cos(a) / 1.08, Math.sin(a) / 0.72)),
    samplePolar((a) => 0.87 + 0.16 * Math.cos(4 * a)),
    samplePolar((a) => 0.96 * polyRadius(a + Math.PI / 4, 4, 0.55)),
  ];

  const r1 = (v) => ((v * 10 + 0.5) | 0) / 10;

  function blendPath(idxA, idxB, t) {
    const a = SHAPES[idxA];
    const b = SHAPES[idxB];
    for (let i = 0; i < N; i++) {
      const r = a[i] + (b[i] - a[i]) * t;
      R_BUF[i] = r;
      X_BUF[i] = CX + r * COS[i];
      Y_BUF[i] = CY + r * SIN[i];
    }
    let d = `M${r1(X_BUF[0])} ${r1(Y_BUF[0])}`;
    for (let i = 0; i < N; i++) {
      const i0 = (i - 1 + N) % N;
      const i2 = (i + 1) % N;
      const i3 = (i + 2) % N;
      const c1x = X_BUF[i] + (X_BUF[i2] - X_BUF[i0]) / 6;
      const c1y = Y_BUF[i] + (Y_BUF[i2] - Y_BUF[i0]) / 6;
      const c2x = X_BUF[i2] - (X_BUF[i3] - X_BUF[i]) / 6;
      const c2y = Y_BUF[i2] - (Y_BUF[i3] - Y_BUF[i]) / 6;
      d += `C${r1(c1x)} ${r1(c1y)} ${r1(c2x)} ${r1(c2y)} ${r1(X_BUF[i2])} ${r1(Y_BUF[i2])}`;
    }
    return d + "Z";
  }

  function easeExpressive(t) {
    const u = t - 1;
    return 1 + 2.35 * u * u * u + 1.35 * u * u;
  }

  const INIT_PATH = blendPath(0, 0, 0);
</script>

<script>
  let { active = false, progress = 0, contained = true, size = 44 } = $props();

  let animPath = $state(INIT_PATH);
  let animAngle = $state(0);

  const pullState = $derived.by(() => {
    const p = Math.max(0, Math.min(1, progress));
    return p < 0.5
      ? { d: blendPath(5, 4, p * 2), angle: p * 180 }
      : { d: blendPath(4, 0, (p - 0.5) * 2), angle: p * 180 };
  });

  $effect(() => {
    if (!active) return;
    if (window.matchMedia?.("(prefers-reduced-motion: reduce)")?.matches) return;
    let rafId = 0;
    const start = performance.now();

    function frame(now) {
      const elapsed = now - start;
      const total = elapsed / 650;
      const step = total | 0;
      animPath = blendPath(step % SHAPES.length, (step + 1) % SHAPES.length, easeExpressive(total - step));
      animAngle = (elapsed * 0.14) % 360;
      rafId = requestAnimationFrame(frame);
    }

    rafId = requestAnimationFrame(frame);
    return () => cancelAnimationFrame(rafId);
  });

  const displayPath = $derived(active ? animPath : pullState.d);
  const displayAngle = $derived(active ? animAngle : pullState.angle);
</script>

<span class="m3-load-ind" class:contained style="width:{size}px;height:{size}px" aria-hidden="true">
  <svg class="m3-load-svg" viewBox="0 0 48 48" style="transform:rotate({displayAngle | 0}deg)">
    <path d={displayPath} fill="currentColor" />
  </svg>
</span>
