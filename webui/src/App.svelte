<!-- SPDX-License-Identifier: GPL-3.0-or-later -->
<script>
  import { onMount } from "svelte";
  import { enableEdgeToEdge, hasBridge } from "./ksu.js";
  import { initAdaptive, isCompact } from "./lib/adaptive.svelte.js";
  import { getActiveLocale, i18n, initI18n, setLocalePref, t } from "./lib/i18n.svelte.js";
  import {
    DEFAULT_FLAGS,
    browseDir,
    flushSyncNow,
    notify,
    refreshPolicyAndApps,
    refreshStatus,
    resetAllRules,
    setFilterEnabled,
    store,
    syncPolicy,
    validPath,
    validPkg,
  } from "./lib/store.svelte.js";
  import NavShell from "./components/NavShell.svelte";
  import PageHeader from "./components/PageHeader.svelte";
  import PullToRefresh from "./components/PullToRefresh.svelte";
  import PackagesView from "./components/PackagesView.svelte";
  import FoldersView from "./components/FoldersView.svelte";
  import SettingsView from "./components/SettingsView.svelte";
  import AppConfigPanel from "./components/AppConfigPanel.svelte";
  import M3Cookie from "./components/M3Cookie.svelte";
  import M3Sheet from "./components/M3Sheet.svelte";

  let tab = $state("scope");
  let pkgMode = $state("scope");
  let sortEpoch = $state(0);
  let openSheet = $state(null);
  let flagPkg = $state("");
  let flagLabel = $state("");
  let addKind = $state("pkg");
  let addTarget = $state("scope");
  let addValue = $state("");
  let resuming = $state(false);

  let historyDepth = 0;
  let ignoreNextPop = false;

  const pageTitle = $derived(
    tab === "scope" ? t("nav.scope")
      : tab === "hidden" ? t("nav.hidden")
        : tab === "folders" ? t("nav.folders")
          : t("nav.settings")
  );
  const isDebug = $derived(store.kv.debug === "1");
  const pageSubtitle = $derived(
    tab === "settings" ? `v${store.kv.ver || "0.2-tests.1"}${isDebug ? " (Debug)" : ""}` : ""
  );

  function selectTab(next) {
    if (next === tab) return;
    tab = next;
    if (next === "scope" || next === "hidden") pkgMode = next;
    if (typeof window !== "undefined" && window.scrollY > 0) window.scrollTo(0, 0);
  }
  const addLabel = $derived(tab === "folders" ? t("label.add_folder") : t("label.add_app"));

  const langOptions = $derived.by(() => {
    const active = getActiveLocale();
    return [
      { code: "auto", name: t("label.system"), sub: t("label.system_desc", { name: active.name }) },
      ...i18n.locales.map((loc) => ({ code: loc.code, name: loc.name, sub: loc.sub || loc.name })),
    ];
  });

  function pushBackState(tag) {
    try {
      window.history.pushState({ khush: tag }, "");
      historyDepth++;
    } catch (_) {}
  }

  function popBackState() {
    if (historyDepth <= 0) return;
    historyDepth--;
    ignoreNextPop = true;
    try { window.history.back(); } catch (_) { ignoreNextPop = false; }
  }

  function showSheet(id) {
    const had = Boolean(openSheet);
    openSheet = id;
    if (!had) pushBackState("sheet");
  }

  function hideSheets(fromPop = false) {
    if (!openSheet) return;
    openSheet = null;
    if (!fromPop) popBackState();
  }

  function openConfigSheet(pkg, label) {
    flagPkg = pkg;
    flagLabel = label || "";
    showSheet("flags");
  }

  function openAddForTab() {
    addKind = tab === "folders" ? "path" : "pkg";
    addTarget = tab === "scope" ? "scope" : "hide";
    addValue = "";
    showSheet("add");
  }

  function handleAddSubmit(e) {
    e.preventDefault();
    const raw = addValue.trim();
    if (addKind === "path") {
      const hp = validPath(raw);
      if (!hp) return notify(t("toast.invalid_path"));
      store.pathSet.add(hp);
      sortEpoch++;
      hideSheets();
      syncPolicy();
      return notify(t("toast.added", { name: hp }));
    }

    const pkg = validPkg(raw);
    if (!pkg) return notify(t("toast.invalid_pkg"));
    if (addTarget === "scope") store.scopeMap.set(pkg, store.scopeMap.get(pkg) || DEFAULT_FLAGS);
    else store.hideSet.add(pkg);
    sortEpoch++;
    hideSheets();
    syncPolicy();
    notify(t("toast.added", { name: pkg }));
  }

  async function handlePullRefresh() {
    try {
      if (store.pendingSync) await flushSyncNow();
      else await Promise.all([refreshStatus(), refreshPolicyAndApps()]);
      sortEpoch++;
      notify(t("toast.synced"));
    } catch (err) {
      notify(err.message);
    }
  }

  async function handleQuickResume() {
    if (!store.loaded || resuming) return;
    resuming = true;
    try {
      await setFilterEnabled(true);
      notify(t("toast.enabled"));
    } catch (err) {
      notify(err.message);
    } finally {
      resuming = false;
    }
  }

  async function selectLocale(code) {
    await setLocalePref(code, true);
    hideSheets();
  }

  async function handleConfirmReset() {
    hideSheets();
    try {
      await resetAllRules();
      sortEpoch++;
      notify(t("toast.reset"));
    } catch (err) {
      notify(err.message);
    }
  }

  onMount(() => {
    enableEdgeToEdge(true);
    const stopAdaptive = initAdaptive();

    const onPop = async () => {
      if (ignoreNextPop) {
        ignoreNextPop = false;
        return;
      }
      if (historyDepth > 0) historyDepth--;
      if (openSheet) return hideSheets(true);
      if (tab === "folders" && store.curDir !== "/sdcard") {
        const parent = store.curDir.slice(0, store.curDir.lastIndexOf("/")) || "/sdcard";
        await browseDir(parent.startsWith("/sdcard") ? parent : "/sdcard");
      }
    };
    window.addEventListener("popstate", onPop);

    (async () => {
      await initI18n();
      if (!hasBridge()) {
        store.loading = false;
        return;
      }
      await Promise.all([refreshStatus(), refreshPolicyAndApps()]);
      sortEpoch++;
    })();

    return () => {
      stopAdaptive();
      window.removeEventListener("popstate", onPop);
    };
  });
</script>

<svg class="kh-svg-defs" aria-hidden="true">
  <symbol id="ico-logo" viewBox="0 0 64 64" fill="none">
    <path d="M19 16V48" stroke="currentColor" stroke-width="6.8" stroke-linecap="round"/>
    <path d="M44 16L25 33L45 48" stroke="currentColor" stroke-width="6.8" stroke-linecap="round" stroke-linejoin="round"/>
    <path d="M13 47L51 17" stroke="var(--md-primary)" stroke-width="6.4" stroke-linecap="round"/>
    <path d="M15 45.5L49 18.5" stroke="currentColor" stroke-width="2.8" stroke-linecap="round" opacity="0.95"/>
  </symbol>
  <symbol id="ico-cookie9" viewBox="0 0 48 48">
    <path d="M24 2C27.2 2 29.1 4.8 32 5.9C34.9 7 38.2 5.9 40.3 8.1C42.5 10.3 41.4 13.5 42.5 16.4C43.6 19.3 46.4 21.1 46.4 24.3C46.4 27.5 43.6 29.4 42.5 32.3C41.4 35.2 42.5 38.4 40.3 40.6C38.1 42.8 34.9 41.7 32 42.8C29.1 43.9 27.2 46.7 24 46.7C20.8 46.7 18.9 43.9 16 42.8C13.1 41.7 9.9 42.8 7.7 40.6C5.5 38.4 6.6 35.2 5.5 32.3C4.4 29.4 1.6 27.5 1.6 24.3C1.6 21.1 4.4 19.3 5.5 16.4C6.6 13.5 5.5 10.3 7.7 8.1C9.9 5.9 13.1 7 16 5.9C18.9 4.8 20.8 2 24 2Z"/>
  </symbol>
  <symbol id="ico-cookie4" viewBox="0 0 48 48">
    <path d="M24 3C28.8 3 31.3 6.5 35.2 7.8C39.2 9.1 45 12.1 45 17.8C45 21.6 42.4 22.8 42.4 24C42.4 25.2 45 26.4 45 30.2C45 35.9 39.2 38.9 35.2 40.2C31.3 41.5 28.8 45 24 45C19.2 45 16.7 41.5 12.8 40.2C8.8 38.9 3 35.9 3 30.2C3 26.4 5.6 25.2 5.6 24C5.6 22.8 3 21.6 3 17.8C3 12.1 8.8 9.1 12.8 7.8C16.7 6.5 19.2 3 24 3Z"/>
  </symbol>
  <symbol id="ico-check" viewBox="0 0 24 24" fill="none">
    <path d="M5 12.8l4.2 4.2L19 7.2" stroke="currentColor" stroke-width="2.8" stroke-linecap="round" stroke-linejoin="round"/>
  </symbol>
  <symbol id="ico-cross" viewBox="0 0 24 24" fill="none">
    <path d="M7 7l10 10M17 7L7 17" stroke="currentColor" stroke-width="2.4" stroke-linecap="round"/>
  </symbol>
  <symbol id="ico-folder" viewBox="0 0 24 24" fill="none">
    <path d="M3.5 7.8A2.8 2.8 0 0 1 6.3 5h3.6c.7 0 1.36.28 1.84.78l1.22 1.22h4.74a2.8 2.8 0 0 1 2.8 2.8v6.4a2.8 2.8 0 0 1-2.8 2.8H6.3a2.8 2.8 0 0 1-2.8-2.8V7.8z" stroke="currentColor" stroke-width="2" stroke-linejoin="round"/>
  </symbol>
  <symbol id="ico-search" viewBox="0 0 24 24" fill="none">
    <circle cx="11" cy="11" r="6.5" stroke="currentColor" stroke-width="2"/>
    <path d="M16 16l4.2 4.2" stroke="currentColor" stroke-width="2" stroke-linecap="round"/>
  </symbol>
  <symbol id="ico-grid" viewBox="0 0 24 24" fill="none">
    <rect x="4" y="4" width="7" height="7" rx="2" stroke="currentColor" stroke-width="1.9"/>
    <rect x="13" y="4" width="7" height="7" rx="2" stroke="currentColor" stroke-width="1.9"/>
    <rect x="4" y="13" width="7" height="7" rx="2" stroke="currentColor" stroke-width="1.9"/>
    <rect x="13" y="13" width="7" height="7" rx="2" stroke="currentColor" stroke-width="1.9"/>
  </symbol>
  <symbol id="ico-trash" viewBox="0 0 24 24" fill="none">
    <path d="M4.5 6.5h15M9 6.5V4.8c0-.44.36-.8.8-.8h4.4c.44 0 .8.36.8.8v1.7m-8.2 0l.85 12.1a2 2 0 0 0 2 1.86h4.7a2 2 0 0 0 2-1.86L17.2 6.5" stroke="currentColor" stroke-width="1.9" stroke-linecap="round" stroke-linejoin="round"/>
  </symbol>
  <symbol id="ico-alert" viewBox="0 0 24 24" fill="none">
    <circle cx="12" cy="12" r="9" stroke="currentColor" stroke-width="2"/>
    <path d="M12 8v4.5M12 16h.01" stroke="currentColor" stroke-width="2.2" stroke-linecap="round"/>
  </symbol>
  <symbol id="ico-plus" viewBox="0 0 24 24" fill="none">
    <path d="M12 5v14M5 12h14" stroke="currentColor" stroke-width="2.3" stroke-linecap="round"/>
  </symbol>
  <symbol id="ico-shield" viewBox="0 0 24 24" fill="currentColor">
    <path d="M12 2.5L4.5 5.7v5.3c0 5 3.2 9.2 7.5 10.8 4.3-1.6 7.5-5.8 7.5-10.8V5.7L12 2.5z"/>
  </symbol>
</svg>

<div class="kh-shell" class:is-compact={isCompact()} class:is-rail={!isCompact()}>
  {#if !isCompact()}
    <NavShell
      activeTab={tab}
      onSelectTab={selectTab}
      showAdd={tab !== "settings"}
      addLabel={t("action.add")}
      onAddClick={openAddForTab}
    />
  {/if}

  <div class="kh-workspace">
    <PullToRefresh onRefresh={handlePullRefresh} disabled={Boolean(openSheet)}>
      <PageHeader title={pageTitle} subtitle={pageSubtitle} />

      <main class="kh-main">
        {#if !hasBridge()}
          <div class="kh-callout" role="status">
            <M3Cookie variant="cookie4" filled={true} size={36}>
              <svg width="20" height="20" viewBox="0 0 64 64" fill="none" aria-hidden="true">
                <use href="#ico-logo" />
              </svg>
            </M3Cookie>
            <span class="kh-callout-body">{t("banner.no_bridge")}</span>
          </div>
        {:else if store.loadError}
          <div class="kh-callout kh-callout-err" role="alert">
            <span class="circle-badge badge-danger callout-badge" aria-hidden="true">
              <svg class="kh-ico kh-ico-sm" viewBox="0 0 24 24" fill="none"><use href="#ico-alert" /></svg>
            </span>
            <span class="kh-callout-body">{t("banner.load_error", { msg: store.loadError })}</span>
            <button type="button" class="m3-btn m3-btn-tonal callout-btn" onclick={handlePullRefresh}>
              {t("action.retry")}
            </button>
          </div>
        {:else if !store.loading && !store.loaded}
          <div class="kh-callout kh-callout-err" role="status">
            <span class="circle-badge badge-danger callout-badge" aria-hidden="true">
              <svg class="kh-ico kh-ico-sm" viewBox="0 0 24 24" fill="none"><use href="#ico-alert" /></svg>
            </span>
            <span class="kh-callout-body">{t("banner.offline")}</span>
            {#if tab !== "settings"}
              <button type="button" class="m3-btn m3-btn-tonal callout-btn" onclick={() => selectTab("settings")}>
                {t("nav.settings")}
              </button>
            {/if}
          </div>
        {:else if !store.loading && store.loaded && !store.enabled && tab !== "settings"}
          <div class="kh-callout kh-callout-warn" role="status">
            <span class="circle-badge badge-import callout-badge" aria-hidden="true">
              <svg class="kh-ico kh-ico-sm" viewBox="0 0 24 24" fill="currentColor">
                <rect x="7.5" y="5.5" width="3" height="13" rx="1.5"/>
                <rect x="13.5" y="5.5" width="3" height="13" rx="1.5"/>
              </svg>
            </span>
            <span class="kh-callout-body">{t("banner.paused")}</span>
            <button
              type="button"
              class="m3-btn m3-btn-filled callout-btn"
              disabled={resuming}
              onclick={handleQuickResume}
            >
              {t("action.enable")}
            </button>
          </div>
        {:else if !store.loading && store.loaded && isDebug && tab !== "settings"}
          <div class="kh-callout kh-callout-warn" role="status">
            <span class="circle-badge badge-import callout-badge" aria-hidden="true">
              <svg class="kh-ico kh-ico-sm" viewBox="0 0 24 24" fill="none"><use href="#ico-alert" /></svg>
            </span>
            <span class="kh-callout-body">{t("banner.debug")}</span>
            <button type="button" class="m3-btn m3-btn-tonal callout-btn" onclick={() => selectTab("settings")}>
              {t("nav.settings")}
            </button>
          </div>
        {/if}

        <div class:tab-hidden={tab !== "scope" && tab !== "hidden"}>
          <PackagesView
            mode={pkgMode}
            active={tab === "scope" || tab === "hidden"}
            {sortEpoch}
            onOpenConfig={openConfigSheet}
          />
        </div>
        {#if tab === "folders"}
          <FoldersView {sortEpoch} onPushFolder={() => pushBackState("folder")} />
        {:else if tab === "settings"}
          <SettingsView
            onOpenLanguage={() => showSheet("lang")}
            onOpenReset={() => showSheet("reset")}
          />
        {/if}
      </main>
    </PullToRefresh>
  </div>

  {#if isCompact()}
    {#if tab !== "settings"}
      <button type="button" class="m3-fab" aria-label={addLabel} onclick={openAddForTab}>
        <svg class="kh-ico" viewBox="0 0 24 24" fill="none" aria-hidden="true"><use href="#ico-plus" /></svg>
      </button>
    {/if}
    <NavShell activeTab={tab} onSelectTab={selectTab} />
  {/if}

  <M3Sheet
    open={openSheet === "flags"}
    title={flagLabel || flagPkg}
    subtitle={flagLabel ? flagPkg : ""}
    monoSub={true}
    onClose={() => hideSheets()}
  >
    {#if flagPkg}
      <AppConfigPanel pkg={flagPkg} label={flagLabel} showHeader={false} />
    {/if}
  </M3Sheet>

  <M3Sheet
    open={openSheet === "add"}
    title={addKind === "path" ? t("label.add_folder") : t("label.add_app")}
    onClose={() => hideSheets()}
  >
    <form onsubmit={handleAddSubmit}>
      <label class="sheet-field-lbl" for="kh-add-input">
        {addKind === "path" ? t("label.add_folder_field") : t("label.add_app_field")}
      </label>
      <div class="sheet-input-wrap">
        <input
          id="kh-add-input"
          class="expressive-input mono"
          type="text"
          bind:value={addValue}
          placeholder={addKind === "path" ? t("input.path") : t("input.manual_pkg")}
          autocomplete="off"
          spellcheck="false"
        />
      </div>
      <div class="sheet-actions">
        <button type="button" class="m3-btn m3-btn-tonal" onclick={() => hideSheets()}>
          {t("action.cancel")}
        </button>
        <button type="submit" class="m3-btn m3-btn-filled">{t("action.add")}</button>
      </div>
    </form>
  </M3Sheet>

  <M3Sheet
    open={openSheet === "lang"}
    title={t("label.language")}
    subtitle={t("label.language_desc")}
    onClose={() => hideSheets()}
  >
    <div class="seg-list">
      {#each langOptions as opt (opt.code)}
        <button
          type="button"
          class="seg-row clickable"
          class:active-row={i18n.prefCode === opt.code}
          onclick={() => selectLocale(opt.code)}
        >
          <div class="row-body">
            <div class="row-title">{opt.name}</div>
            <div class="row-sub">{opt.sub}</div>
          </div>
          <span class="lang-radio" class:on={i18n.prefCode === opt.code} aria-hidden="true">
            {#if i18n.prefCode === opt.code}
              <svg width="14" height="14" viewBox="0 0 24 24" fill="none">
                <use href="#ico-check" />
              </svg>
            {/if}
          </span>
        </button>
      {/each}
    </div>
  </M3Sheet>

  <M3Sheet open={openSheet === "reset"} title={t("reset.title")} onClose={() => hideSheets()}>
    <p class="sheet-desc">{t("reset.desc")}</p>
    <div class="sheet-actions">
      <button type="button" class="m3-btn m3-btn-tonal" onclick={() => hideSheets()}>
        {t("action.cancel")}
      </button>
      <button type="button" class="m3-btn m3-btn-danger" onclick={handleConfirmReset}>
        {t("action.reset")}
      </button>
    </div>
  </M3Sheet>

  {#if store.toastMsg}
    <div class="kh-toast" role="status">{store.toastMsg}</div>
  {/if}
</div>
