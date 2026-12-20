<!-- SPDX-License-Identifier: GPL-3.0-or-later -->
<script>
  import { untrack } from "svelte";
  import { hasBridge } from "../ksu.js";
  import { isExpanded } from "../lib/adaptive.svelte.js";
  import { t } from "../lib/i18n.svelte.js";
  import {
    DEFAULT_FLAGS,
    ensureSystemInfoLoaded,
    makePkgEntry,
    store,
    syncPolicy,
  } from "../lib/store.svelte.js";
  import AppAvatar from "./AppAvatar.svelte";
  import AppConfigPanel from "./AppConfigPanel.svelte";
  import M3ConnectedGroup from "./M3ConnectedGroup.svelte";
  import M3Cookie from "./M3Cookie.svelte";
  import M3LoadingIndicator from "./M3LoadingIndicator.svelte";
  import M3Switch from "./M3Switch.svelte";

  const STRIDE = 77;
  const OVERSCAN = 5;
  const VIRT_THRESHOLD = 28;

  let { mode = "scope", active = true, sortEpoch = 0, onOpenConfig } = $props();

  let query = $state("");
  let showSystem = $state(false);
  let selectedOnly = $state(false);
  let sortBy = $state("name");
  let hiddenKind = $state("hide");
  let selectedDetailPkg = $state(null);
  let pinnedActive = $state.raw(new Set());

  let filterEl = $state(null);
  let menuEl = $state(null);
  let otherListEl = $state(null);
  let startRow = $state(0);
  let viewH = $state(typeof window !== "undefined" ? window.innerHeight : 850);
  let listTop = 0;

  const isScope = $derived(mode === "scope");
  const activeSet = $derived(hiddenKind === "allow" ? store.allowSet : store.hideSet);
  const filterActive = $derived(showSystem || selectedOnly || sortBy !== "name");

  function isOn(pkg) {
    return isScope ? store.scopeMap.has(pkg) : activeSet.has(pkg);
  }

  function capturePinSnapshot() {
    pinnedActive = new Set(isScope ? store.scopeMap.keys() : activeSet);
  }

  $effect(() => {
    mode;
    showSystem;
    selectedOnly;
    sortBy;
    hiddenKind;
    sortEpoch;
    store.packages;
    store.loading;
    untrack(() => capturePinSnapshot());
  });

  $effect(() => {
    mode;
    showSystem;
    selectedOnly;
    sortBy;
    hiddenKind;
    query;
    if (window.scrollY > 0) window.scrollTo(0, 0);
  });

  $effect(() => {
    if (showSystem) ensureSystemInfoLoaded();
  });

  function syncStartRow() {
    const sy = typeof window !== "undefined" ? (window.scrollY || 0) : 0;
    const relTop = Math.max(0, sy - listTop);
    const next = Math.max(0, Math.floor(relTop / STRIDE) - OVERSCAN);
    if (next !== startRow) startRow = next;
  }

  function measureListTop() {
    if (!otherListEl || !active) return;
    listTop = otherListEl.getBoundingClientRect().top + (window.scrollY || 0);
    syncStartRow();
  }

  $effect(() => {
    if (!active) return;
    let raf = 0;
    let needMeasure = true;
    const syncViewport = () => {
      raf = 0;
      if (needMeasure) {
        needMeasure = false;
        const nh = window.innerHeight || 850;
        if (nh !== viewH) viewH = nh;
        measureListTop();
      } else {
        syncStartRow();
      }
    };
    const onScroll = () => {
      if (!raf) raf = requestAnimationFrame(syncViewport);
    };
    const onResize = () => {
      needMeasure = true;
      if (!raf) raf = requestAnimationFrame(syncViewport);
    };
    raf = requestAnimationFrame(syncViewport);
    window.addEventListener("scroll", onScroll, { passive: true });
    window.addEventListener("resize", onResize, { passive: true });
    return () => {
      if (raf) cancelAnimationFrame(raf);
      window.removeEventListener("scroll", onScroll);
      window.removeEventListener("resize", onResize);
    };
  });

  const kindOptions = $derived([
    { value: "hide", label: t("list.hidden") },
    { value: "allow", label: t("list.allowed") },
  ]);

  const partitioned = $derived.by(() => {
    const q = query.trim().toLowerCase();
    const pinned = [];
    const other = [];
    const seen = new Set();

    for (const item of store.packages) {
      const isPin = pinnedActive.has(item.pkg);
      if (selectedOnly && !isPin) continue;
      if (!showSystem && store.hasUserFilter && !isPin && !item.isUser) continue;
      if (q && !item.search.includes(q)) continue;
      seen.add(item.pkg);
      if (isPin) pinned.push(item);
      else other.push(item);
    }

    for (const pkg of pinnedActive) {
      if (seen.has(pkg)) continue;
      const entry = store.pkgIndex.get(pkg) || makePkgEntry(pkg);
      if (q && !entry.search.includes(q)) continue;
      pinned.push(entry);
    }

    if (sortBy === "pkg") {
      const byPkg = (a, b) => (a.pkg < b.pkg ? -1 : a.pkg > b.pkg ? 1 : 0);
      pinned.sort(byPkg);
      other.sort(byPkg);
    }

    return { pinned, other, total: pinned.length + other.length };
  });

  $effect(() => {
    if (!active) return;
    partitioned.pinned.length;
    partitioned.other.length;
    otherListEl;
    const id = requestAnimationFrame(measureListTop);
    return () => cancelAnimationFrame(id);
  });

  const poolState = $derived.by(() => {
    const list = partitioned.other;
    const len = list.length;
    if (len <= VIRT_THRESHOLD) return { virtual: false, totalH: 0, slots: null };

    const poolSize = Math.min(len, Math.max(20, Math.ceil(viewH / STRIDE) + OVERSCAN * 2));
    const start = Math.max(0, Math.min(len - poolSize, startRow));
    const slots = new Array(poolSize);

    for (let i = 0; i < poolSize; i++) {
      const absIdx = start + i;
      const slotId = absIdx % poolSize;
      slots[slotId] = {
        slotId,
        r: list[absIdx],
        y: absIdx * STRIDE,
        first: absIdx === 0,
        last: absIdx === len - 1,
      };
    }

    return { virtual: true, totalH: len * STRIDE - 3, slots };
  });

  const activeCount = $derived.by(() => {
    let n = 0;
    for (const r of partitioned.pinned) if (isOn(r.pkg)) n++;
    for (const r of partitioned.other) if (isOn(r.pkg)) n++;
    return n;
  });

  const effectiveDetailPkg = $derived.by(() => {
    if (!isScope || !isExpanded()) return null;
    if (selectedDetailPkg && store.scopeMap.has(selectedDetailPkg)) return selectedDetailPkg;
    for (const r of partitioned.pinned) if (store.scopeMap.has(r.pkg)) return r.pkg;
    for (const r of partitioned.other) if (store.scopeMap.has(r.pkg)) return r.pkg;
    return null;
  });

  const effectiveDetailLabel = $derived(
    effectiveDetailPkg ? (store.pkgIndex.get(effectiveDetailPkg)?.label || "") : ""
  );

  const searchPlaceholder = $derived(
    partitioned.total > 0 ? t("search.apps_count", { n: partitioned.total }) : t("search.placeholder")
  );

  function toggleRow(r, next) {
    if (isScope) {
      if (next) {
        store.scopeMap.set(r.pkg, store.scopeMap.get(r.pkg) || DEFAULT_FLAGS);
        selectedDetailPkg = r.pkg;
      } else {
        store.scopeMap.delete(r.pkg);
        if (selectedDetailPkg === r.pkg) selectedDetailPkg = null;
      }
    } else if (next) {
      activeSet.add(r.pkg);
    } else {
      activeSet.delete(r.pkg);
    }
    syncPolicy();
  }

  function handleRowClick(r, on) {
    if (!isScope || !on) return;
    selectedDetailPkg = r.pkg;
    if (!isExpanded()) onOpenConfig(r.pkg, r.label);
  }

  function selectAllVisible() {
    menuEl?.hidePopover?.();
    for (const list of [partitioned.pinned, partitioned.other]) {
      for (const r of list) {
        if (isScope) store.scopeMap.set(r.pkg, store.scopeMap.get(r.pkg) || DEFAULT_FLAGS);
        else activeSet.add(r.pkg);
      }
    }
    capturePinSnapshot();
    syncPolicy();
  }

  function invertVisible() {
    menuEl?.hidePopover?.();
    for (const list of [partitioned.pinned, partitioned.other]) {
      for (const r of list) {
        if (isScope) {
          if (store.scopeMap.has(r.pkg)) store.scopeMap.delete(r.pkg);
          else store.scopeMap.set(r.pkg, DEFAULT_FLAGS);
        } else if (activeSet.has(r.pkg)) {
          activeSet.delete(r.pkg);
        } else {
          activeSet.add(r.pkg);
        }
      }
    }
    capturePinSnapshot();
    syncPolicy();
  }

  function clearAll() {
    menuEl?.hidePopover?.();
    if (isScope) {
      store.scopeMap.clear();
      selectedDetailPkg = null;
    } else {
      activeSet.clear();
    }
    capturePinSnapshot();
    syncPolicy();
  }
</script>

{#snippet rowContent(r, on)}
  <AppAvatar pkg={r.pkg} label={r.label} active={on} />
  <div class="row-body">
    <div class="row-title-line">
      <span class="row-title" class:mono={!r.label}>{r.label || r.pkg}</span>
      {#if r.workUid > 0}
        <span class="work-tag">{t("label.work")}</span>
      {/if}
    </div>
    {#if r.label}
      <div class="row-sub mono">{r.pkg}</div>
    {:else if !r.uid && !r.isUser}
      <div class="row-sub">{t("label.manual")}</div>
    {/if}
  </div>
{/snippet}

{#snippet appRow(r, first, last, yPos)}
  {@const on = isOn(r.pkg)}
  {@const canConfig = isScope && on}
  <div
    class="seg-row app-row"
    class:row-first={first}
    class:row-last={last}
    class:active-row={on}
    class:focused-row={canConfig && isExpanded() && effectiveDetailPkg === r.pkg}
    style={yPos !== null ? `transform:translate3d(0,${yPos}px,0)` : ""}
  >
    {#if canConfig}
      <button type="button" class="row-main-btn" onclick={() => handleRowClick(r, on)}>
        {@render rowContent(r, on)}
      </button>
    {:else}
      <div class="row-main">
        {@render rowContent(r, on)}
      </div>
    {/if}

    <div class="row-trailing">
      {#if canConfig}
        <span class="v-sep" aria-hidden="true"></span>
      {/if}
      <M3Switch checked={on} label={r.label || r.pkg} onToggle={(next) => toggleRow(r, next)} />
    </div>
  </div>
{/snippet}

{#snippet filterOption(role, checked, label, onClick, icon)}
  <button
    type="button"
    class="pop-menu-item"
    class:checked
    {role}
    aria-checked={checked}
    onclick={onClick}
  >
    {@render icon()}
    <span class="pop-lbl">{label}</span>
    {#if checked}
      <svg class="pop-chk" viewBox="0 0 24 24" fill="none" aria-hidden="true">
        <use href="#ico-check" />
      </svg>
    {/if}
  </button>
{/snippet}

<div class:adaptive-split={isScope && isExpanded()} class:kh-narrow={!(isScope && isExpanded())}>
  <div>
    <div class="search-wrap">
      <div class="search-bar">
        <svg class="kh-ico" viewBox="0 0 24 24" fill="none" aria-hidden="true" style="color:var(--md-on-surface-variant)">
          <use href="#ico-search" />
        </svg>
        <label class="sr-only" for="kh-search-input">{searchPlaceholder}</label>
        <input
          id="kh-search-input"
          class="search-input"
          type="search"
          bind:value={query}
          placeholder={searchPlaceholder}
          autocomplete="off"
          spellcheck="false"
        />
        {#if query}
          <button type="button" class="m3-icon-btn ghost" aria-label="Clear" onclick={() => (query = "")}>
            <svg class="kh-ico kh-ico-sm" viewBox="0 0 24 24" fill="none" aria-hidden="true">
              <use href="#ico-cross" />
            </svg>
          </button>
        {/if}
        <button
          type="button"
          class="m3-icon-btn ghost filter-anchor-btn"
          class:filter-on={filterActive}
          aria-label={t("action.filter")}
          popovertarget="kh-filter-menu"
        >
          <svg class="kh-ico kh-ico-sm" viewBox="0 0 24 24" fill="none" aria-hidden="true">
            <path d="M4 6.5h16M7 12h10M10 17.5h4" stroke="currentColor" stroke-width="2.1" stroke-linecap="round"/>
          </svg>
        </button>
        <button
          type="button"
          class="m3-icon-btn ghost menu-anchor-btn"
          aria-label="More"
          popovertarget="kh-batch-menu"
        >
          <svg class="kh-ico kh-ico-sm" viewBox="0 0 24 24" fill="currentColor" aria-hidden="true">
            <circle cx="12" cy="6" r="1.6"/>
            <circle cx="12" cy="12" r="1.6"/>
            <circle cx="12" cy="18" r="1.6"/>
          </svg>
        </button>
      </div>

      <div bind:this={filterEl} id="kh-filter-menu" popover="auto" class="pop-menu pop-filter" role="menu">
        <div class="pop-group">
          {@render filterOption("menuitemcheckbox", showSystem, t("filter.system"), () => (showSystem = !showSystem), icoGrid)}
          {@render filterOption("menuitemcheckbox", selectedOnly, t("filter.selected"), () => (selectedOnly = !selectedOnly), icoSelected)}
        </div>
        <div class="pop-group">
          {@render filterOption("menuitemradio", sortBy === "name", t("sort.name"), () => { sortBy = "name"; filterEl?.hidePopover?.(); }, icoSortName)}
          {@render filterOption("menuitemradio", sortBy === "pkg", t("sort.pkg"), () => { sortBy = "pkg"; filterEl?.hidePopover?.(); }, icoSortPkg)}
        </div>
      </div>

      {#snippet icoGrid()}
        <svg class="kh-ico kh-ico-sm" viewBox="0 0 24 24" fill="none" aria-hidden="true"><use href="#ico-grid" /></svg>
      {/snippet}
      {#snippet icoSelected()}
        <svg class="kh-ico kh-ico-sm" viewBox="0 0 24 24" fill="none" aria-hidden="true">
          <circle cx="12" cy="12" r="8.5" stroke="currentColor" stroke-width="1.9"/>
          <path d="M8.5 12.4l2.4 2.4 4.8-5" stroke="currentColor" stroke-width="2" stroke-linecap="round" stroke-linejoin="round"/>
        </svg>
      {/snippet}
      {#snippet icoSortName()}
        <svg class="kh-ico kh-ico-sm" viewBox="0 0 24 24" fill="none" aria-hidden="true">
          <path d="M5 17l3.5-10L12 17M6.2 14h4.6M15 7h5l-5 10h5" stroke="currentColor" stroke-width="1.85" stroke-linecap="round" stroke-linejoin="round"/>
        </svg>
      {/snippet}
      {#snippet icoSortPkg()}
        <svg class="kh-ico kh-ico-sm" viewBox="0 0 24 24" fill="none" aria-hidden="true">
          <path d="M8 7l-4 5 4 5M16 7l4 5-4 5M13.5 5.5l-3 13" stroke="currentColor" stroke-width="1.9" stroke-linecap="round" stroke-linejoin="round"/>
        </svg>
      {/snippet}

      <div bind:this={menuEl} id="kh-batch-menu" popover="auto" class="pop-menu" role="menu">
        <div class="pop-group">
          <button type="button" class="pop-menu-item" role="menuitem" onclick={selectAllVisible}>
            <span class="pop-lbl">{t("action.select_visible")}</span>
          </button>
          <button type="button" class="pop-menu-item" role="menuitem" onclick={invertVisible}>
            <span class="pop-lbl">{t("action.invert_visible")}</span>
          </button>
          <button type="button" class="pop-menu-item" role="menuitem" onclick={clearAll}>
            <span class="pop-lbl">{t("action.clear_selected")}</span>
          </button>
        </div>
      </div>
    </div>

    {#if !isScope}
      <M3ConnectedGroup options={kindOptions} value={hiddenKind} onChange={(v) => (hiddenKind = v)} />
      {#if hiddenKind === "allow"}
        <div class="kind-hint">{t("list.allowed_hint")}</div>
      {/if}
    {/if}

    {#if store.loading && hasBridge()}
      <div class="loading-box" role="status" aria-live="polite">
        <M3LoadingIndicator active={true} contained={true} size={52} />
        <span class="loading-lbl">{t("state.loading_apps")}</span>
      </div>
    {:else if !partitioned.total}
      <div class="empty-card">
        <M3Cookie variant="cookie9" size={56}>
          <svg class="kh-ico" viewBox="0 0 24 24" fill="none">
            <use href={query.trim() ? "#ico-search" : "#ico-grid"} />
          </svg>
        </M3Cookie>
        <div>
          {query.trim() ? t("empty.search") : selectedOnly ? t("empty.selected") : t("empty.apps")}
        </div>
        {#if query.trim() || selectedOnly}
          <button
            type="button"
            class="m3-btn m3-btn-tonal-soft"
            onclick={() => { query = ""; selectedOnly = false; }}
          >
            {t("action.clear_filters")}
          </button>
        {/if}
      </div>
    {:else}
      {#if partitioned.pinned.length}
        <div class="seg-section">
          <div class="sec-overline">{t("section.active")} · {activeCount}</div>
          <div class="seg-list">
            {#each partitioned.pinned as r, idx (r.pkg)}
              {@render appRow(r, idx === 0, idx === partitioned.pinned.length - 1, null)}
            {/each}
          </div>
        </div>
      {/if}

      {#if partitioned.other.length}
        <div class="seg-section">
          {#if partitioned.pinned.length}
            <div class="sec-overline">{t("section.other")}</div>
          {/if}
          {#if poolState.virtual}
            <div bind:this={otherListEl} class="seg-list virtual-pool" style="height:{poolState.totalH}px">
              {#each poolState.slots as s (s.slotId)}
                {@render appRow(s.r, s.first, s.last, s.y)}
              {/each}
            </div>
          {:else}
            <div bind:this={otherListEl} class="seg-list">
              {#each partitioned.other as r, idx (r.pkg)}
                {@render appRow(r, idx === 0, idx === partitioned.other.length - 1, null)}
              {/each}
            </div>
          {/if}
        </div>
      {/if}
    {/if}
  </div>

  {#if isScope && isExpanded()}
    <aside class="detail-pane">
      {#if effectiveDetailPkg}
        <AppConfigPanel pkg={effectiveDetailPkg} label={effectiveDetailLabel} showHeader={true} />
      {:else}
        <div class="detail-empty">
          <M3Cookie variant="cookie9" size={56}>
            <svg class="kh-ico" viewBox="0 0 24 24" fill="currentColor"><use href="#ico-shield" /></svg>
          </M3Cookie>
          <div>{t("label.select_app_hint")}</div>
        </div>
      {/if}
    </aside>
  {/if}
</div>
