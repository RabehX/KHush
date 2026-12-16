<!-- SPDX-License-Identifier: GPL-3.0-or-later -->
<script>
  import { store } from "../lib/store.svelte.js";

  let { title, subtitle = "" } = $props();
</script>

<header class="kh-page-hdr">
  <div class="page-title-block">
    <div class="page-title-row">
      <h1 class="page-title">{title}</h1>
      {#if store.pendingSync || store.syncing}
        <span class="hdr-sync-dot" aria-hidden="true"></span>
      {/if}
    </div>
    {#if subtitle}
      <div class="page-sub mono">{subtitle}</div>
    {/if}
  </div>
</header>
