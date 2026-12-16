/* SPDX-License-Identifier: GPL-3.0-or-later */
import { exec, hasBridge, hasIo, ioReadText, ioWriteText } from "../ksu.js";

const STORAGE_KEY = "khush_locale";
const UI_CONF_PATH = "/data/adb/khush/ui.conf";

class I18nState {
  locales = $state.raw([{ code: "en", name: "English", sub: "English", dir: "ltr" }]);
  prefCode = $state("auto");
  activeCode = $state("en");
  dir = $state("ltr");
  baseDict = $state.raw({});
  activeDict = $state.raw({});
}

export const i18n = new I18nState();

async function fetchJson(url) {
  const res = await fetch(url, { cache: "no-cache" });
  if (!res.ok) throw new Error(`HTTP ${res.status}`);
  return res.json();
}

function matchSystemLocale() {
  const nav = (navigator.language || "en").toLowerCase();
  const base = nav.split("-")[0];
  return (
    i18n.locales.find((l) => l.code.toLowerCase() === nav)
    || i18n.locales.find((l) => l.code.toLowerCase() === base || l.code.toLowerCase().startsWith(base + "-"))
    || i18n.locales[0]
  );
}

async function readSavedPref() {
  let raw = hasIo() ? ioReadText(UI_CONF_PATH) : null;
  if (!raw && hasBridge()) {
    try {
      const { errno, stdout } = await exec(`cat '${UI_CONF_PATH}' 2>/dev/null`);
      if (errno === 0) raw = stdout;
    } catch (_) {}
  }
  const m = raw && raw.match(/^lang=([a-zA-Z0-9_-]+)/m);
  if (m) return m[1];
  try { return localStorage.getItem(STORAGE_KEY) || "auto"; } catch (_) { return "auto"; }
}

function writeSavedPref(code) {
  try { localStorage.setItem(STORAGE_KEY, code); } catch (_) {}
  if (hasIo()) {
    ioWriteText(UI_CONF_PATH, `lang=${code}\n`, true);
  } else if (hasBridge() && /^[a-zA-Z0-9_-]{2,16}$/.test(code)) {
    exec(`mkdir -p /data/adb/khush && printf 'lang=%s\\n' '${code}' > '${UI_CONF_PATH}'`).catch(() => {});
  }
}

export const getActiveLocale = () =>
  i18n.locales.find((l) => l.code === i18n.activeCode) || i18n.locales[0];

export function t(key, vars) {
  let text = i18n.activeDict[key] ?? i18n.baseDict[key] ?? key;
  if (vars) {
    for (const [k, v] of Object.entries(vars)) text = text.replace(`{${k}}`, String(v));
  }
  return text;
}

export async function setLocalePref(code, persist = true) {
  const validPref = code === "auto" || i18n.locales.some((l) => l.code === code) ? code : "auto";
  i18n.prefCode = validPref;
  const entry = validPref === "auto"
    ? matchSystemLocale()
    : (i18n.locales.find((l) => l.code === validPref) || i18n.locales[0]);

  i18n.activeCode = entry.code;
  i18n.dir = entry.dir === "rtl" ? "rtl" : "ltr";
  i18n.activeDict = entry.code === "en"
    ? i18n.baseDict
    : await fetchJson(`./locales/${entry.code}.json`).catch(() => i18n.baseDict);

  document.documentElement.lang = entry.code;
  document.documentElement.dir = i18n.dir;
  if (persist) writeSavedPref(validPref);
  return entry;
}

export async function initI18n() {
  const [manifest, baseDict, saved] = await Promise.all([
    fetchJson("./locales/index.json").catch(() => null),
    fetchJson("./locales/en.json").catch(() => ({})),
    readSavedPref(),
  ]);
  if (Array.isArray(manifest) && manifest.length) {
    i18n.locales = manifest.filter((x) => x?.code && x?.name);
  }
  i18n.baseDict = baseDict || {};
  return setLocalePref(saved, false);
}
