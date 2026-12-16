<!-- SPDX-License-Identifier: GPL-3.0-or-later -->
<script>
  import { t } from "../lib/i18n.svelte.js";
  import { DEFAULT_FLAGS, FLAGS, PROFILES, store, syncPolicy } from "../lib/store.svelte.js";
  import AppAvatar from "./AppAvatar.svelte";
  import M3ConnectedGroup from "./M3ConnectedGroup.svelte";
  import M3Switch from "./M3Switch.svelte";

  let { pkg, label = "", showHeader = true } = $props();

  const curFlags = $derived(store.scopeMap.get(pkg) || DEFAULT_FLAGS);
  const isAllow = $derived((curFlags & FLAGS.ALLOWLIST) !== 0);
  const layers = $derived(curFlags & FLAGS.LAYERS_MASK);

  const profileValue = $derived(
    layers === PROFILES.IPC_ONLY ? "ipc"
      : layers === PROFILES.STANDARD ? "standard"
        : layers === PROFILES.STRICT ? "strict"
          : ""
  );

  const profileDescKey = $derived(
    layers === PROFILES.IPC_ONLY ? "profile.ipc_desc"
      : layers === PROFILES.STANDARD ? "profile.standard_desc"
        : layers === PROFILES.STRICT ? "profile.strict_desc"
          : "profile.custom_desc"
  );

  const modeOptions = $derived([
    { value: "deny", label: t("mode.denylist") },
    { value: "allow", label: t("mode.allowlist") },
  ]);

  const profileOptions = $derived([
    { value: "ipc", label: t("profile.ipc") },
    { value: "standard", label: t("profile.standard") },
    { value: "strict", label: t("profile.strict") },
  ]);

  const layerDefs = $derived([
    { bit: FLAGS.BINDER, name: t("flag.binder"), desc: t("flag.binder_desc") },
    { bit: FLAGS.VFS_STAT, name: t("flag.vfs"), desc: t("flag.vfs_desc") },
    { bit: FLAGS.VFS_DENTS, name: t("flag.dents"), desc: t("flag.dents_desc") },
    { bit: FLAGS.STRIP_BULK, name: t("flag.bulk"), desc: t("flag.bulk_desc") },
    { bit: FLAGS.VFS_PRIO, name: t("flag.prio"), desc: t("flag.prio_desc") },
    { bit: FLAGS.VFS_LOGV, name: t("flag.logv"), desc: t("flag.logv_desc") },
  ]);

  function setFlags(next) {
    store.scopeMap.set(pkg, next);
    syncPolicy();
  }

  function handleMode(val) {
    setFlags(val === "allow" ? (curFlags | FLAGS.ALLOWLIST) : (curFlags & ~FLAGS.ALLOWLIST));
  }

  function handleProfile(val) {
    const prof = val === "ipc" ? PROFILES.IPC_ONLY : val === "strict" ? PROFILES.STRICT : PROFILES.STANDARD;
    setFlags((curFlags & FLAGS.ALLOWLIST) | prof);
  }

  function toggleLayer(bit, on) {
    const next = on ? (curFlags | bit) : (curFlags & ~bit);
    if ((next & FLAGS.LAYERS_MASK) !== 0) setFlags(next);
  }
</script>

{#if showHeader}
  <div class="sheet-app-hdr">
    <AppAvatar {pkg} {label} active={true} />
    <div style="min-width:0;flex:1">
      <div class="sheet-title">{label || pkg}</div>
      {#if label}
        <div class="sheet-sub mono">{pkg}</div>
      {/if}
    </div>
  </div>
{/if}

<div class="cfg-sec">
  <div class="cfg-lbl">{t("mode.label")}</div>
  <M3ConnectedGroup options={modeOptions} value={isAllow ? "allow" : "deny"} onChange={handleMode} />
  <div class="cfg-hint">{t(isAllow ? "mode.allowlist_desc" : "mode.denylist_desc")}</div>
</div>

<div class="cfg-sec">
  <div class="cfg-lbl">{t("profile.label")}</div>
  <M3ConnectedGroup options={profileOptions} value={profileValue} onChange={handleProfile} />
  <div class="cfg-hint">{t(profileDescKey)}</div>
</div>

<div class="cfg-sec">
  <div class="cfg-lbl">{t("layers.label")}</div>
  <div class="seg-list">
    {#each layerDefs as d (d.bit)}
      <div class="seg-row">
        <div class="row-body">
          <div class="row-title">{d.name}</div>
          <div class="row-sub-wrap">{d.desc}</div>
        </div>
        <M3Switch checked={(curFlags & d.bit) !== 0} label={d.name} onToggle={(on) => toggleLayer(d.bit, on)} />
      </div>
    {/each}
  </div>
</div>
