<!-- SPDX-License-Identifier: GPL-3.0-or-later -->
<script>
  let { options = [], value = "", onChange } = $props();
</script>

<div class="conn-group" role="radiogroup">
  {#each options as opt (opt.value)}
    <button
      type="button"
      role="radio"
      aria-checked={value === opt.value}
      class="conn-btn"
      class:selected={value === opt.value}
      onclick={() => value !== opt.value && onChange?.(opt.value)}
    >
      {opt.label}
    </button>
  {/each}
</div>
