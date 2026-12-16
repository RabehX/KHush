<!-- SPDX-License-Identifier: GPL-3.0-or-later -->
<script>
  let { variant = "cookie9", filled = false, size = 44, children } = $props();
</script>

<div class="cookie-badge" class:filled style="width:{size}px;height:{size}px" aria-hidden="true">
  <svg class="cookie-svg" viewBox="0 0 48 48" fill="currentColor">
    <use href={variant === "cookie4" ? "#ico-cookie4" : "#ico-cookie9"} />
  </svg>
  <span class="cookie-fg">{@render children?.()}</span>
</div>
