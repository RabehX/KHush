<!-- SPDX-License-Identifier: GPL-3.0-or-later -->
<script>
  import { adaptive, isCompact } from "../lib/adaptive.svelte.js";
  import { t } from "../lib/i18n.svelte.js";

  let { activeTab, onSelectTab, showAdd = false, addLabel = "", onAddClick = null } = $props();

  const items = $derived([
    { id: "scope", label: t("nav.scope") },
    { id: "hidden", label: t("nav.hidden") },
    { id: "folders", label: t("nav.folders") },
    { id: "settings", label: t("nav.settings") },
  ]);
</script>

{#snippet tabIcon(id, selected)}
  {#if id === "scope"}
    {#if selected}
      <svg class="kh-ico" viewBox="0 0 24 24" fill="currentColor" aria-hidden="true"><use href="#ico-shield" /></svg>
    {:else}
      <svg class="kh-ico" viewBox="0 0 24 24" fill="none" aria-hidden="true">
        <path d="M12 3l7 3v5c0 4.6-3 8.4-7 10-4-1.6-7-5.4-7-10V6l7-3z" stroke="currentColor" stroke-width="1.9" stroke-linejoin="round"/>
      </svg>
    {/if}
  {:else if id === "hidden"}
    <svg class="kh-ico" viewBox="0 0 24 24" fill="none" aria-hidden="true">
      <path d="M3 3l18 18M10.58 10.58a2.5 2.5 0 0 0 3.54 3.54M9.88 5.24A9.8 9.8 0 0 1 12 5c6 0 9.5 7 9.5 7a16.8 16.8 0 0 1-3.17 4.02M6.24 6.24A16.7 16.7 0 0 0 2.5 12s3.5 7 9.5 7a9.7 9.7 0 0 0 3.76-.74" stroke="currentColor" stroke-width={selected ? "2.35" : "1.9"} stroke-linecap="round" stroke-linejoin="round"/>
    </svg>
  {:else if id === "folders"}
    {#if selected}
      <svg class="kh-ico" viewBox="0 0 24 24" fill="currentColor" aria-hidden="true">
        <path d="M5.5 4.5A2.5 2.5 0 0 0 3 7v10a2.5 2.5 0 0 0 2.5 2.5h13A2.5 2.5 0 0 0 21 17V9.5A2.5 2.5 0 0 0 18.5 7h-6.3l-2-2.5H5.5z"/>
      </svg>
    {:else}
      <svg class="kh-ico" viewBox="0 0 24 24" fill="none" aria-hidden="true"><use href="#ico-folder" /></svg>
    {/if}
  {:else if selected}
    <svg class="kh-ico" viewBox="0 0 24 24" fill="currentColor" aria-hidden="true">
      <path fill-rule="evenodd" clip-rule="evenodd" d="M10 2.5a1.5 1.5 0 0 1 4 0v.2a7.5 7.5 0 0 1 2.1.9l.15-.15a1.5 1.5 0 0 1 2.83 2.83l-.15.15c.39.65.69 1.36.87 2.07h.2a1.5 1.5 0 0 1 0 4h-.2a7.5 7.5 0 0 1-.87 2.07l.15.15a1.5 1.5 0 0 1-2.83 2.83l-.15-.15a7.5 7.5 0 0 1-2.1.87v.2a1.5 1.5 0 0 1-4 0v-.2a7.5 7.5 0 0 1-2.1-.87l-.15.15a1.5 1.5 0 0 1-2.83-2.83l.15-.15a7.5 7.5 0 0 1-.87-2.07h-.2a1.5 1.5 0 0 1 0-4h.2c.18-.71.48-1.42.87-2.07l-.15-.15a1.5 1.5 0 0 1 2.83-2.83l.15.15a7.5 7.5 0 0 1 2.1-.9v-.2zM12 8.75a3.25 3.25 0 1 0 0 6.5 3.25 3.25 0 0 0 0-6.5z"/>
    </svg>
  {:else}
    <svg class="kh-ico" viewBox="0 0 24 24" fill="none" aria-hidden="true">
      <circle cx="12" cy="12" r="3" stroke="currentColor" stroke-width="1.9"/>
      <path d="M19.4 15a1.65 1.65 0 0 0 .33 1.82l.06.06a2 2 0 1 1-2.83 2.83l-.06-.06a1.65 1.65 0 0 0-1.82-.33 1.65 1.65 0 0 0-1 1.51V21a2 2 0 1 1-4 0v-.09A1.65 1.65 0 0 0 9 19.4a1.65 1.65 0 0 0-1.82.33l-.06.06a2 2 0 1 1-2.83-2.83l.06-.06a1.65 1.65 0 0 0 .33-1.82 1.65 1.65 0 0 0-1.51-1H3a2 2 0 1 1 0-4h.09A1.65 1.65 0 0 0 4.6 9a1.65 1.65 0 0 0-.33-1.82l-.06-.06a2 2 0 1 1 2.83-2.83l.06.06a1.65 1.65 0 0 0 1.82.33H9a1.65 1.65 0 0 0 1-1.51V3a2 2 0 1 1 4 0v.09a1.65 1.65 0 0 0 1 1.51 1.65 1.65 0 0 0 1.82-.33l.06-.06a2 2 0 1 1 2.83 2.83l-.06.06a1.65 1.65 0 0 0-.33 1.82V9c.26.6.85 1 1.51 1H21a2 2 0 1 1 0 4h-.09c-.66 0-1.25.4-1.51 1z" stroke="currentColor" stroke-width="1.7"/>
    </svg>
  {/if}
{/snippet}

{#if isCompact()}
  <nav class="kh-bottom-nav" aria-label="Navigation">
    {#each items as it (it.id)}
      <button
        type="button"
        class="nav-btn"
        class:active={activeTab === it.id}
        aria-current={activeTab === it.id ? "page" : undefined}
        onclick={() => onSelectTab(it.id)}
      >
        <span class="nav-pill">
          {@render tabIcon(it.id, activeTab === it.id)}
        </span>
        <span class="nav-lbl">{it.label}</span>
      </button>
    {/each}
  </nav>
{:else}
  <aside class="kh-rail" class:expanded={adaptive.railExpanded} aria-label="Navigation">
    <div class="rail-top">
      <button
        type="button"
        class="m3-icon-btn ghost"
        aria-label="Toggle navigation"
        aria-expanded={adaptive.railExpanded}
        onclick={() => (adaptive.railExpanded = !adaptive.railExpanded)}
      >
        <svg class="kh-ico" viewBox="0 0 24 24" fill="none" aria-hidden="true">
          <path d="M4 7h16M4 12h16M4 17h16" stroke="currentColor" stroke-width="2" stroke-linecap="round"/>
        </svg>
      </button>
      {#if adaptive.railExpanded}
        <span class="rail-brand">KHush</span>
      {/if}
    </div>

    {#if showAdd && onAddClick}
      <button type="button" class="rail-add" aria-label={addLabel} onclick={onAddClick}>
        <svg class="kh-ico" viewBox="0 0 24 24" fill="none" aria-hidden="true"><use href="#ico-plus" /></svg>
        {#if adaptive.railExpanded}
          <span>{addLabel}</span>
        {/if}
      </button>
    {/if}

    {#each items as it (it.id)}
      <button
        type="button"
        class="rail-item"
        class:active={activeTab === it.id}
        aria-current={activeTab === it.id ? "page" : undefined}
        onclick={() => onSelectTab(it.id)}
      >
        <span class="nav-pill">
          {@render tabIcon(it.id, activeTab === it.id)}
        </span>
        <span class="nav-lbl">{it.label}</span>
      </button>
    {/each}
  </aside>
{/if}
