<!-- SPDX-License-Identifier: GPL-3.0-or-later -->
<script>
  let { checked = false, disabled = false, label = "", onToggle } = $props();

  function handleClick(e) {
    e.stopPropagation();
    if (!disabled) onToggle?.(!checked);
  }
</script>

<button
  type="button"
  role="switch"
  aria-checked={checked}
  aria-label={label}
  {disabled}
  class="m3-sw"
  class:on={checked}
  onclick={handleClick}
>
  <span class="m3-sw-thumb" aria-hidden="true">
    <svg width="15" height="15" viewBox="0 0 24 24" fill="none">
      <use href={checked ? "#ico-check" : "#ico-cross"} />
    </svg>
  </span>
</button>
