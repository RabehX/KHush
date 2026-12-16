<!-- SPDX-License-Identifier: GPL-3.0-or-later -->
<script>
  import { untrack } from "svelte";
  import { t } from "../lib/i18n.svelte.js";
  import { browseDir, store, syncPolicy } from "../lib/store.svelte.js";
  import M3Cookie from "./M3Cookie.svelte";
  import M3Switch from "./M3Switch.svelte";

  let { sortEpoch = 0, onPushFolder } = $props();
  let pinnedPaths = $state.raw(new Set());

  $effect(() => {
    store.curDir;
    store.dirEntries;
    sortEpoch;
    untrack(() => { pinnedPaths = new Set(store.pathSet); });
  });

  const crumbs = $derived.by(() => {
    const rel = (store.curDir || "/sdcard").replace(/^\/sdcard\/?/, "");
    const items = [{ label: "/sdcard", path: "/sdcard" }];
    let acc = "/sdcard";
    if (rel) {
      for (const part of rel.split("/")) {
        acc += "/" + part;
        items.push({ label: part, path: acc });
      }
    }
    return items;
  });

  const partitioned = $derived.by(() => {
    const cur = store.curDir || "/sdcard";
    const seen = new Set();
    const pinned = [];
    const other = [];

    for (const d of store.dirEntries) {
      seen.add(d.path);
      const row = { name: d.name, path: d.path, navigable: true, custom: false };
      if (pinnedPaths.has(d.path)) pinned.push(row);
      else other.push(row);
    }

    if (cur === "/sdcard") {
      for (const p of Array.from(pinnedPaths).sort()) {
        if (seen.has(p) || !store.pathSet.has(p)) continue;
        pinned.push({
          name: p.split("/").pop() || p,
          path: p,
          navigable: p.startsWith("/sdcard/"),
          custom: true,
        });
      }
    }
    return { pinned, other, total: pinned.length + other.length };
  });

  const activeCount = $derived.by(() => {
    let n = 0;
    for (const r of partitioned.pinned) if (store.pathSet.has(r.path)) n++;
    for (const r of partitioned.other) if (store.pathSet.has(r.path)) n++;
    return n;
  });

  async function enterDir(path) {
    onPushFolder?.();
    await browseDir(path);
  }

  function togglePath(path, checked) {
    if (checked) store.pathSet.add(path);
    else store.pathSet.delete(path);
    syncPolicy();
  }
</script>

{#snippet folderContent(r, on)}
  <M3Cookie variant={on ? "cookie9" : "cookie4"} filled={on}>
    <svg class="kh-ico kh-ico-sm" viewBox="0 0 24 24" fill="none"><use href="#ico-folder" /></svg>
  </M3Cookie>
  <div class="row-body">
    <div class="row-title">{r.name}</div>
    <div class="row-sub mono">{r.path}</div>
  </div>
{/snippet}

{#snippet folderRow(r)}
  {@const on = store.pathSet.has(r.path)}
  <div class="seg-row" class:active-row={on}>
    {#if r.navigable}
      <button type="button" class="row-main-btn" onclick={() => enterDir(r.path)}>
        {@render folderContent(r, on)}
      </button>
    {:else}
      <div class="row-main">
        {@render folderContent(r, on)}
      </div>
    {/if}

    <div class="row-trailing">
      {#if r.custom && !r.navigable}
        <button
          type="button"
          class="m3-icon-btn ghost"
          aria-label={r.path}
          onclick={() => togglePath(r.path, false)}
        >
          <svg class="kh-ico kh-ico-sm" viewBox="0 0 24 24" fill="none"><use href="#ico-trash" /></svg>
        </button>
      {:else}
        <span class="v-sep" aria-hidden="true"></span>
        <M3Switch checked={on} label={r.path} onToggle={(next) => togglePath(r.path, next)} />
      {/if}
    </div>
  </div>
{/snippet}

<div class="kh-narrow">
  <nav class="kh-crumbs" aria-label="Path">
    {#each crumbs as c, idx (c.path)}
      {#if idx > 0}
        <span class="crumb-sep">/</span>
      {/if}
      {#if idx === crumbs.length - 1}
        <span class="crumb-cur" aria-current="page">{c.label}</span>
      {:else}
        <button type="button" class="crumb-btn" onclick={() => browseDir(c.path)}>{c.label}</button>
      {/if}
    {/each}
  </nav>

  {#if !partitioned.total}
    <div class="empty-card">
      <M3Cookie variant="cookie4" size={56}>
        <svg class="kh-ico" viewBox="0 0 24 24" fill="none">
          <use href="#ico-folder" />
        </svg>
      </M3Cookie>
      <div>{t("empty.folders")}</div>
    </div>
  {:else}
    {#if partitioned.pinned.length}
      <div class="seg-section">
        <div class="sec-overline">{t("section.active")} · {activeCount}</div>
        <div class="seg-list">
          {#each partitioned.pinned as r (r.path)}
            {@render folderRow(r)}
          {/each}
        </div>
      </div>
    {/if}

    {#if partitioned.other.length}
      <div class="seg-section">
        {#if partitioned.pinned.length}
          <div class="sec-overline">{t("section.other")}</div>
        {/if}
        <div class="seg-list">
          {#each partitioned.other as r (r.path)}
            {@render folderRow(r)}
          {/each}
        </div>
      </div>
    {/if}
  {/if}
</div>
