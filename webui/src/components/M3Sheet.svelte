<!-- SPDX-License-Identifier: GPL-3.0-or-later -->
<script>
  let { open = false, title = "", subtitle = "", monoSub = false, onClose, children } = $props();

  let startY = 0;
  let dragY = $state(0);

  function onKeyDown(e) {
    if (open && e.key === "Escape") onClose?.();
  }

  function onTouchStart(e) {
    startY = e.touches[0].clientY;
    dragY = 0;
  }

  function onTouchMove(e) {
    const dy = e.touches[0].clientY - startY;
    if (dy > 0) dragY = dy;
  }

  function onTouchEnd() {
    if (dragY > 85) onClose?.();
    dragY = 0;
  }
</script>

<svelte:window onkeydown={onKeyDown} />

{#if open}
  <div
    class="sheet-overlay"
    role="presentation"
    onclick={(e) => { if (e.target === e.currentTarget) onClose?.(); }}
  >
    <div
      class="sheet-panel"
      role="dialog"
      aria-modal="true"
      aria-label={title}
      tabindex="-1"
      style={dragY ? `transform: translateY(${dragY}px); transition: none;` : ""}
    >
      <div
        class="sheet-handle-bar"
        role="presentation"
        ontouchstart={onTouchStart}
        ontouchmove={onTouchMove}
        ontouchend={onTouchEnd}
      >
        <div class="sheet-handle"></div>
      </div>

      {#if title}
        <div class="sheet-hdr">
          <div class="sheet-title">{title}</div>
          {#if subtitle}
            <div class="sheet-sub" class:mono={monoSub}>{subtitle}</div>
          {/if}
        </div>
      {/if}

      <div class="sheet-scroll">
        {@render children?.()}
      </div>
    </div>
  </div>
{/if}
