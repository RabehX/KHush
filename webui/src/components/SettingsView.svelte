<!-- SPDX-License-Identifier: GPL-3.0-or-later -->
<script>
  import { apiSummary } from "../ksu.js";
  import { getActiveLocale, i18n, t } from "../lib/i18n.svelte.js";
  import {
    exportBackup,
    exportBugReport,
    importBackupText,
    notify,
    readBootLog,
    recalibrate,
    refreshStatus,
    setFilterEnabled,
    store,
  } from "../lib/store.svelte.js";
  import M3Cookie from "./M3Cookie.svelte";
  import M3Switch from "./M3Switch.svelte";

  let { onOpenLanguage, onOpenReset } = $props();

  let fileInput = $state(null);
  let diagOpen = $state(false);
  let calibrating = $state(false);
  let toggling = $state(false);
  let exportingReport = $state(false);

  const isDebug = $derived(store.kv.debug === "1");

  async function handleMasterToggle(next) {
    if (!store.loaded || toggling) return;
    toggling = true;
    try {
      await setFilterEnabled(next);
      notify(store.enabled ? t("toast.enabled") : t("toast.paused"));
    } catch (err) {
      notify(err.message);
    } finally {
      toggling = false;
    }
  }

  const langValue = $derived.by(() => {
    const active = getActiveLocale();
    return i18n.prefCode === "auto"
      ? `${t("label.system")} (${active.name})`
      : active.name;
  });

  const diagPairs = $derived.by(() => {
    const kv = store.kv;
    const loaded = store.loaded;
    const codesOk = Number(kv.codes || 0) > 0;
    const appsOk = loaded && Number(kv.binder || 0) > 0 && codesOk;
    const filesOk = loaded && (Number(kv.vfs || 0) > 0 || Number(kv.dents || 0) > 0);
    const readyOk = loaded && kv.calib === "1" && kv.tcalib === "1" && codesOk;

    const pairs = [
      { k: t("diag.engine"), v: loaded ? t("diag.running") : t("status.unloaded"), tone: loaded ? "ok" : "err" },
      { k: t("diag.apps"), v: appsOk ? t("status.active") : t("diag.unavailable"), tone: appsOk ? "ok" : "err" },
      { k: t("diag.files"), v: filesOk ? t("status.active") : t("diag.unavailable"), tone: filesOk ? "ok" : "err" },
      {
        k: t("diag.ready"),
        v: loaded ? (readyOk ? t("diag.ready_ok") : t("diag.needs_repair")) : t("diag.unavailable"),
        tone: loaded ? (readyOk ? "ok" : "warn") : "err",
      },
    ];
    if (isDebug) pairs.push({ k: t("diag.build"), v: t("diag.debug"), tone: "warn" });
    return pairs;
  });

  async function toggleDiag() {
    diagOpen = !diagOpen;
    if (diagOpen) await refreshStatus();
  }

  async function handleExport() {
    try {
      await exportBackup();
      notify(t("toast.exported"));
    } catch (err) {
      notify(err.message);
    }
  }

  async function handleImportFile(e) {
    const file = e.currentTarget.files?.[0];
    e.currentTarget.value = "";
    if (!file) return;
    try {
      const count = await importBackupText(await file.text());
      notify(count ? t("toast.imported", { n: count }) : t("toast.import_empty"));
    } catch (err) {
      notify(err.message);
    }
  }

  async function handleCopyReport() {
    const raw = Object.entries(store.kv).map(([k, v]) => `${k}=${v}`).join(" ");
    let report = `KHush ${store.kv.ver || "0.2-tests.1"} | api=${apiSummary()} | ${raw || "unloaded"}`;
    if (!store.loaded) {
      const bootLog = await readBootLog();
      if (bootLog) report += `\n${bootLog}`;
    }
    try {
      if (navigator.clipboard?.writeText) {
        await navigator.clipboard.writeText(report);
      } else {
        const ta = document.createElement("textarea");
        ta.value = report;
        ta.style.position = "fixed";
        ta.style.opacity = "0";
        document.body.appendChild(ta);
        ta.select();
        document.execCommand("copy");
        ta.remove();
      }
      notify(t("toast.copied"));
    } catch (err) {
      notify(err.message);
    }
  }

  async function handleExportReport() {
    if (exportingReport) return;
    exportingReport = true;
    try {
      await exportBugReport();
      notify(t("toast.report_saved"));
    } catch (err) {
      notify(err.message);
    } finally {
      exportingReport = false;
    }
  }

  async function handleCalibrate() {
    calibrating = true;
    try {
      await recalibrate();
      notify(t("toast.calibrated"));
    } catch (err) {
      notify(err.message);
    } finally {
      calibrating = false;
    }
  }
</script>

<div class="kh-narrow">
  <div class="seg-section">
    <div class="sec-overline">{t("section.general")}</div>
    <div class="seg-list">
      <button type="button" class="seg-row clickable" onclick={onOpenLanguage}>
        <span class="circle-badge badge-lang" aria-hidden="true">
          <svg class="kh-ico" viewBox="0 0 24 24" fill="none">
            <circle cx="12" cy="12" r="8.8" stroke="currentColor" stroke-width="1.9"/>
            <path d="M3.8 9.2h16.4M3.8 14.8h16.4M12 3.2a12.8 12.8 0 0 0 0 17.6M12 3.2a12.8 12.8 0 0 1 0 17.6" stroke="currentColor" stroke-width="1.7"/>
          </svg>
        </span>
        <div class="row-body">
          <div class="row-title">{t("label.language")}</div>
          <div class="row-sub">{langValue}</div>
        </div>
      </button>

      <button type="button" class="seg-row clickable" onclick={handleExport}>
        <span class="circle-badge badge-export" aria-hidden="true">
          <svg class="kh-ico" viewBox="0 0 24 24" fill="none">
            <path d="M12 3.5v11m0 0l-4-4m4 4l4-4M4.5 16.8v1.9a2.3 2.3 0 0 0 2.3 2.3h10.4a2.3 2.3 0 0 0 2.3-2.3v-1.9" stroke="currentColor" stroke-width="1.95" stroke-linecap="round" stroke-linejoin="round"/>
          </svg>
        </span>
        <div class="row-body">
          <div class="row-title">{t("label.export")}</div>
          <div class="row-sub">{t("label.export_desc")}</div>
        </div>
      </button>

      <button type="button" class="seg-row clickable" onclick={() => fileInput?.click()}>
        <span class="circle-badge badge-import" aria-hidden="true">
          <svg class="kh-ico" viewBox="0 0 24 24" fill="none">
            <path d="M12 14.5v-11m0 0l-4 4m4-4l4 4M4.5 16.8v1.9a2.3 2.3 0 0 0 2.3 2.3h10.4a2.3 2.3 0 0 0 2.3-2.3v-1.9" stroke="currentColor" stroke-width="1.95" stroke-linecap="round" stroke-linejoin="round"/>
          </svg>
        </span>
        <div class="row-body">
          <div class="row-title">{t("label.import")}</div>
          <div class="row-sub">{t("label.import_desc")}</div>
        </div>
      </button>

      <button type="button" class="seg-row clickable" onclick={onOpenReset}>
        <span class="circle-badge badge-danger" aria-hidden="true">
          <svg class="kh-ico" viewBox="0 0 24 24" fill="none"><use href="#ico-trash" /></svg>
        </span>
        <div class="row-body">
          <div class="row-title danger-text">{t("label.reset")}</div>
          <div class="row-sub">{t("label.reset_desc")}</div>
        </div>
      </button>
    </div>
  </div>

  <input
    bind:this={fileInput}
    type="file"
    accept=".conf,.txt,text/plain,*/*"
    hidden
    onchange={handleImportFile}
  />

  <div class="seg-section">
    <div class="sec-overline">{t("section.engine")}</div>
    <div class="seg-list">
      <div class="seg-row" class:active-row={store.loaded && store.enabled}>
        <button
          type="button"
          class="row-main-btn"
          disabled={!store.loaded || toggling}
          onclick={() => handleMasterToggle(!store.enabled)}
        >
          <span class="circle-badge badge-export" aria-hidden="true">
            <svg class="kh-ico" viewBox="0 0 24 24" fill="none">
              <path d="M12 3.5v8M7.5 6.2a7.5 7.5 0 1 0 9 0" stroke="currentColor" stroke-width="2" stroke-linecap="round"/>
            </svg>
          </span>
          <div class="row-body">
            <div class="row-title">{t("label.enable_khush")}</div>
            <div class="row-sub">
              {!store.loaded
                ? t("status.unloaded")
                : store.enabled
                  ? t("label.enable_khush_desc")
                  : t("label.enable_khush_paused")}
            </div>
          </div>
        </button>
        <M3Switch
          checked={store.loaded && store.enabled}
          disabled={!store.loaded || toggling}
          label={t("label.enable_khush")}
          onToggle={(v) => handleMasterToggle(v)}
        />
      </div>

      <button
        type="button"
        class="seg-row clickable"
        aria-expanded={diagOpen}
        onclick={toggleDiag}
      >
        <span class="circle-badge badge-export" aria-hidden="true">
          <svg class="kh-ico" viewBox="0 0 24 24" fill="none">
            <path d="M4 12.5h3.5l2.2-5 4.2 9.5 2.4-4.5H20" stroke="currentColor" stroke-width="2" stroke-linecap="round" stroke-linejoin="round"/>
          </svg>
        </span>
        <div class="row-body">
          <div class="row-title">{t("label.diagnostics")}</div>
          <div class="row-sub">
            {store.loaded ? (store.enabled ? t("status.active") : t("status.paused")) : t("status.unloaded")}
          </div>
        </div>
        <svg
          class="kh-ico kh-ico-sm diag-chev"
          class:open={diagOpen}
          viewBox="0 0 24 24"
          fill="none"
          aria-hidden="true"
        >
          <path d="M6.5 9.5L12 15l5.5-5.5" stroke="currentColor" stroke-width="2.1" stroke-linecap="round" stroke-linejoin="round"/>
        </svg>
      </button>

      {#if diagOpen}
        <div class="seg-row diag-body-row">
          <div class="diag-inner">
            <dl class="diag-list">
              {#each diagPairs as item (item.k)}
                <div class="diag-line">
                  <dt>{item.k}</dt>
                  <dd class={item.tone}>{item.v}</dd>
                </div>
              {/each}
            </dl>
            <div class="diag-actions">
              <button
                type="button"
                class="m3-btn m3-btn-filled"
                disabled={exportingReport}
                onclick={handleExportReport}
              >
                {t("action.export_report")}
              </button>
              <button type="button" class="m3-btn m3-btn-outlined" onclick={handleCopyReport}>
                {t("action.copy_report")}
              </button>
              <button
                type="button"
                class="m3-btn m3-btn-tonal-soft"
                disabled={calibrating}
                onclick={handleCalibrate}
              >
                {t("action.recalibrate")}
              </button>
            </div>
          </div>
        </div>
      {/if}
    </div>
  </div>

  <div class="seg-section">
    <div class="sec-overline">{t("section.about")}</div>
    <div class="about-card">
      <div class="about-left">
        <M3Cookie variant="cookie9" filled={true} size={46}>
          <svg width="24" height="24" viewBox="0 0 64 64" fill="none">
            <use href="#ico-logo"/>
          </svg>
        </M3Cookie>
        <div style="min-width:0">
          <div class="about-title">KHush <span class="mono">v{store.kv.ver || "0.2-tests.1"}{isDebug ? "-debug" : ""}</span></div>
          <div class="about-sub">Shhh... nothing to see here. · RabehX</div>
        </div>
      </div>
      <a
        class="m3-btn m3-btn-tonal-soft"
        style="text-decoration:none"
        href="https://github.com/RabehX/KHush"
        target="_blank"
        rel="noopener"
      >
        GitHub
      </a>
    </div>
  </div>
</div>
