<!-- SPDX-License-Identifier: GPL-3.0-or-later -->
<script module>
  const loadedIcons = new Set();
</script>

<script>
  import { hasBridge } from "../ksu.js";
  import { monogram } from "../lib/store.svelte.js";
  import M3Cookie from "./M3Cookie.svelte";

  let { pkg, label = "", active = false } = $props();
  let imgEl = $state(null);
  let loaded = $state(false);
  let failed = $state(false);
  let lastPkg = "";

  $effect(() => {
    const cur = pkg;
    if (cur !== lastPkg) {
      lastPkg = cur;
      failed = false;
      loaded = loadedIcons.has(cur);
    }
    if (!loaded && imgEl && imgEl.getAttribute("src") === `ksu://icon/${cur}` && imgEl.complete && imgEl.naturalWidth > 0) {
      loadedIcons.add(cur);
      loaded = true;
    }
  });

  function handleLoad() {
    loadedIcons.add(pkg);
    loaded = true;
  }
</script>

<div class="av-wrap">
  {#if !loaded || failed}
    <M3Cookie variant={active ? "cookie9" : "cookie4"} filled={active}>
      {monogram(pkg, label)}
    </M3Cookie>
  {/if}
  {#if hasBridge() && !failed}
    <img
      bind:this={imgEl}
      class="av-img"
      class:loaded
      src={`ksu://icon/${pkg}`}
      width="44"
      height="44"
      alt=""
      loading="lazy"
      decoding="async"
      onload={handleLoad}
      onerror={() => (failed = true)}
    />
  {/if}
</div>
