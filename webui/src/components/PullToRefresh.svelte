<!-- SPDX-License-Identifier: GPL-3.0-or-later -->
<script>
  import M3LoadingIndicator from "./M3LoadingIndicator.svelte";

  let { onRefresh, disabled = false, children } = $props();

  const THRESHOLD = 74;
  const MAX_PULL = 124;
  const REST_Y = 58;
  const HIDE_Y = -56;

  let pullY = $state(0);
  let pulling = $state(false);
  let refreshing = $state(false);
  let crossedThreshold = $state(false);
  let hostEl = $state(null);

  let tracking = false;
  let moveAttached = false;
  let startX = 0;
  let startY = 0;

  const progress = $derived(Math.min(1, pullY / THRESHOLD));
  const pillY = $derived(refreshing ? REST_Y : pullY > 0 ? Math.min(MAX_PULL, pullY - 22) : HIDE_Y);
  const pillScale = $derived(refreshing ? 1 : 0.62 + 0.38 * progress);
  const pillOpacity = $derived(refreshing ? 1 : Math.min(1, progress * 1.35));

  const scrollTopNow = () => window.scrollY || document.documentElement.scrollTop || 0;

  function detachMove() {
    if (moveAttached && hostEl) {
      hostEl.removeEventListener("touchmove", handleTouchMove);
      moveAttached = false;
    }
  }

  function handleTouchStart(e) {
    detachMove();
    if (disabled || refreshing || e.touches.length !== 1 || scrollTopNow() > 2) {
      tracking = false;
      return;
    }
    if (e.target?.closest?.("input, textarea, select, .sheet-overlay, .kh-crumbs")) {
      tracking = false;
      return;
    }
    const t = e.touches[0];
    startX = t.clientX;
    startY = t.clientY;
    tracking = true;
    crossedThreshold = false;
    pulling = false;
    if (hostEl) {
      hostEl.addEventListener("touchmove", handleTouchMove, { passive: false });
      moveAttached = true;
    }
  }

  function handleTouchMove(e) {
    if (!tracking || disabled || refreshing || e.touches.length !== 1) return;
    const t = e.touches[0];
    const dy = t.clientY - startY;
    if (!pulling) {
      if (dy <= 6) {
        if (dy < -4) {
          tracking = false;
          detachMove();
        }
        return;
      }
      if (Math.abs(t.clientX - startX) > dy * 1.1 || scrollTopNow() > 2) {
        tracking = false;
        detachMove();
        return;
      }
      pulling = true;
    }
    if (dy <= 0) {
      pullY = 0;
      return;
    }
    if (e.cancelable) e.preventDefault();
    const damped = MAX_PULL * (1 - Math.exp(-(dy - 6) / 148));
    pullY = damped;
    if (damped >= THRESHOLD && !crossedThreshold) {
      crossedThreshold = true;
      try { navigator.vibrate?.(10); } catch (_) {}
    } else if (damped < THRESHOLD * 0.9) {
      crossedThreshold = false;
    }
  }

  async function handleTouchEnd() {
    detachMove();
    if (!tracking) return;
    tracking = false;
    const go = pulling && pullY >= THRESHOLD;
    pulling = false;
    pullY = 0;
    if (!go) return;

    refreshing = true;
    const started = performance.now();
    try {
      await onRefresh?.();
    } finally {
      const wait = 440 - (performance.now() - started);
      if (wait > 0) await new Promise((r) => setTimeout(r, wait));
      refreshing = false;
    }
  }

  $effect(() => {
    const el = hostEl;
    if (!el) return;
    el.addEventListener("touchstart", handleTouchStart, { passive: true });
    el.addEventListener("touchend", handleTouchEnd, { passive: true });
    el.addEventListener("touchcancel", handleTouchEnd, { passive: true });
    return () => {
      detachMove();
      el.removeEventListener("touchstart", handleTouchStart);
      el.removeEventListener("touchend", handleTouchEnd);
      el.removeEventListener("touchcancel", handleTouchEnd);
    };
  });
</script>

<div class="ptr-host" bind:this={hostEl}>
  <div class="ptr-anchor" aria-hidden="true">
    <div
      class="ptr-pill"
      class:settling={!pulling}
      style="transform:translate3d(-50%,{pillY.toFixed(1)}px,0) scale({pillScale.toFixed(3)});opacity:{pillOpacity.toFixed(3)}"
    >
      <M3LoadingIndicator active={refreshing} {progress} contained={true} size={46} />
    </div>
  </div>
  {@render children()}
</div>
