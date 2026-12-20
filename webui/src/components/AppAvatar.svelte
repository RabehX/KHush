<!-- SPDX-License-Identifier: GPL-3.0-or-later -->
<script module>
  const loadedIcons = new Set();
  const failedIcons = new Set();
</script>

<script>
  import { hasBridge } from "../ksu.js";
  import { monogram } from "../lib/store.svelte.js";
  import M3Cookie from "./M3Cookie.svelte";

  let { pkg, label = "", active = false } = $props();
  let imgEl = $state(null);
  let imgSrc = $state("");
  let loaded = $state(false);
  let failed = $state(false);

  $effect(() => {
    const cur = pkg;
    const bridge = hasBridge();
    if (!bridge || !cur || failedIcons.has(cur)) {
      imgSrc = "";
      loaded = false;
      failed = true;
      return;
    }

    const url = `ksu://icon/${cur}`;
    failed = false;
    if (loadedIcons.has(cur)) {
      imgSrc = url;
      loaded = true;
      return;
    }

    loaded = false;
    imgSrc = "";
    const timer = setTimeout(() => {
      imgSrc = url;
    }, 60);
    return () => clearTimeout(timer);
  });

  function handleLoad() {
    if (!imgSrc || imgSrc !== `ksu://icon/${pkg}`) return;
    if (imgEl && imgEl.naturalWidth === 0) return;
    loadedIcons.add(pkg);
    loaded = true;
  }

  function handleError() {
    if (!imgSrc || imgSrc !== `ksu://icon/${pkg}`) return;
    failedIcons.add(pkg);
    failed = true;
    loaded = false;
  }
</script>

<div class="av-wrap">
  <span class="av-fallback" class:is-hidden={loaded && !failed}>
    <M3Cookie variant={active ? "cookie9" : "cookie4"} filled={active}>
      {monogram(pkg, label)}
    </M3Cookie>
  </span>
  {#if imgSrc && !failed}
    <img
      bind:this={imgEl}
      class="av-img"
      class:loaded
      src={imgSrc}
      width="44"
      height="44"
      alt=""
      decoding="async"
      onload={handleLoad}
      onerror={handleError}
    />
  {/if}
</div>
