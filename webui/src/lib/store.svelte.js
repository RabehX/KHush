/* SPDX-License-Identifier: GPL-3.0-or-later */
import { SvelteMap, SvelteSet } from "svelte/reactivity";
import {
  execOk,
  getModuleInfo,
  getPackagesInfo,
  hasBridge,
  hasIo,
  ioListSubdirs,
  ioReadText,
  ioWriteText,
  listPackages,
  nativeToast,
  textToBase64,
} from "../ksu.js";
import { t } from "./i18n.svelte.js";

const POLICY_PATH = "/data/adb/khush/policy.conf";
const BACKUP_PATH = "/sdcard/Download/khush-policy.conf";
const PKG_RE = /^[a-zA-Z0-9._]{1,95}$/;
const PATH_RE = /^\/[a-zA-Z0-9._/@+-]{1,126}$/;
const COLLATOR = new Intl.Collator(undefined, { sensitivity: "base" });
const yieldMain = () => (typeof requestAnimationFrame === "function"
  ? new Promise((r) => requestAnimationFrame(() => r()))
  : new Promise((r) => setTimeout(r, 0)));

export const FLAGS = {
  BINDER: 0x001,
  VFS_STAT: 0x002,
  STRIP_BULK: 0x004,
  VFS_DENTS: 0x008,
  VFS_PRIO: 0x010,
  VFS_LOGV: 0x020,
  ALLOWLIST: 0x100,
  LAYERS_MASK: 0x03f,
  VALID_MASK: 0x13f,
};

export const PROFILES = {
  IPC_ONLY: 0x001,
  STANDARD: 0x00b,
  STRICT: 0x03f,
};

export const DEFAULT_FLAGS = PROFILES.STANDARD;

const MOD_DIR_RE = /^\/[a-zA-Z0-9._/-]+$/;
let cachedDir = null;
function modDir() {
  if (!cachedDir) {
    const info = getModuleInfo();
    const raw = typeof info?.moduleDir === "string" ? info.moduleDir.replace(/\/+$/, "") : "";
    cachedDir = MOD_DIR_RE.test(raw) && !raw.includes("..")
      ? raw
      : "/data/adb/modules/khush";
  }
  return cachedDir;
}
const ctlPath = () => `${modDir()}/bin/khush-ctl`;

export const validPkg = (s) => (typeof s === "string" && PKG_RE.test(s) ? s : null);

export function validPath(s) {
  if (typeof s !== "string") return null;
  const clean = s.replace(/\/+$/, "");
  return PATH_RE.test(clean) ? clean : null;
}

export function monogram(pkg, label) {
  const src = (label || pkg || "?").trim();
  if (label && src.length >= 1) return src.slice(0, 2).toUpperCase();
  const i = src.lastIndexOf(".");
  return (i >= 0 ? src.slice(i + 1) : src).slice(0, 2).toUpperCase();
}

export function parseWatchFlags(raw) {
  if (raw == null) return DEFAULT_FLAGS;
  const s = String(raw).trim().toLowerCase();
  if (!s) return DEFAULT_FLAGS;

  if (/^(0x[0-9a-f]+|[0-9]+)$/.test(s)) {
    const n = s.startsWith("0x") ? parseInt(s, 16) : parseInt(s, 10);
    if (!Number.isFinite(n) || n <= 0) return DEFAULT_FLAGS;
    if (n === 1) return PROFILES.IPC_ONLY;
    if (n === 3) return PROFILES.STANDARD;
    if (n === 7) return PROFILES.STRICT;
    const masked = n & FLAGS.VALID_MASK;
    return (masked & FLAGS.LAYERS_MASK) ? masked : (masked | DEFAULT_FLAGS);
  }

  let mode = 0;
  let layers = 0;
  for (const rawTok of s.split(",")) {
    const tok = rawTok.trim();
    if (!tok) continue;
    if (tok === "allow" || tok === "allowlist" || tok === "iso" || tok === "isolation") mode = FLAGS.ALLOWLIST;
    else if (tok === "deny" || tok === "denylist" || tok === "selective") mode = 0;
    else if (tok === "ipc" || tok === "ipc_only" || tok === "light") layers = PROFILES.IPC_ONLY;
    else if (tok === "std" || tok === "standard") layers = PROFILES.STANDARD;
    else if (tok === "strict") layers = PROFILES.STRICT;
    else if (/^(0x[0-9a-f]+|[0-9]+)$/.test(tok)) {
      const n = tok.startsWith("0x") ? parseInt(tok, 16) : parseInt(tok, 10);
      if (Number.isFinite(n)) {
        layers |= n & FLAGS.LAYERS_MASK;
        mode |= n & FLAGS.ALLOWLIST;
      }
    }
  }
  return mode | (layers || DEFAULT_FLAGS);
}

export function formatWatchSpec(flags) {
  const f = (flags & FLAGS.VALID_MASK) || DEFAULT_FLAGS;
  const isAllow = (f & FLAGS.ALLOWLIST) !== 0;
  const layers = (f & FLAGS.LAYERS_MASK) || DEFAULT_FLAGS;
  const prof = layers === PROFILES.IPC_ONLY ? "ipc"
    : layers === PROFILES.STANDARD ? "standard"
      : layers === PROFILES.STRICT ? "strict"
        : null;

  if (!isAllow && prof === "standard") return "";
  if (isAllow && prof === "standard") return "allow";
  if (prof) return isAllow ? `allow,${prof}` : prof;
  return `0x${(isAllow ? (FLAGS.ALLOWLIST | layers) : layers).toString(16)}`;
}

function parseKv(text) {
  const out = {};
  for (const tok of (text || "").trim().split(/\s+/)) {
    const i = tok.indexOf("=");
    if (i > 0) out[tok.slice(0, i)] = tok.slice(i + 1);
  }
  return out;
}

function parsePolicyText(text) {
  const scope = [];
  const hide = [];
  const allow = [];
  const paths = [];
  for (const raw of (text || "").split(/\r?\n/)) {
    const s = raw.trim();
    if (!s || s.startsWith("#")) continue;
    if (s.startsWith("watch=")) {
      const idx = s.indexOf(":", 6);
      const pkg = validPkg(idx >= 0 ? s.slice(6, idx) : s.slice(6));
      if (pkg) scope.push([pkg, parseWatchFlags(idx >= 0 ? s.slice(idx + 1) : undefined)]);
    } else if (s.startsWith("hide=")) {
      const pkg = validPkg(s.slice(5));
      if (pkg) hide.push(pkg);
    } else if (s.startsWith("allow=")) {
      const pkg = validPkg(s.slice(6));
      if (pkg) allow.push(pkg);
    } else if (s.startsWith("hidepath=")) {
      const hp = validPath(s.slice(9));
      if (hp) paths.push(hp);
    }
  }
  return { scope, hide, allow, paths };
}

function replaceMap(target, entries) {
  target.clear();
  for (const [k, v] of entries) target.set(k, v);
}

function replaceSet(target, items) {
  target.clear();
  for (const item of items) target.add(item);
}

class KhushStore {
  loading = $state(true);
  loadError = $state("");
  loaded = $state(false);
  enabled = $state(false);
  pendingSync = $state(false);
  syncing = $state(false);
  kv = $state.raw({});
  packages = $state.raw([]);
  pkgIndex = new Map();
  hasUserFilter = $state(false);
  scopeMap = new SvelteMap();
  hideSet = new SvelteSet();
  allowSet = new SvelteSet();
  pathSet = new SvelteSet();
  curDir = $state("/sdcard");
  dirEntries = $state.raw([]);
  toastMsg = $state("");
}

export const store = new KhushStore();

let toastTimer = null;
export function notify(msg) {
  if (nativeToast(msg)) return;
  store.toastMsg = String(msg);
  clearTimeout(toastTimer);
  toastTimer = setTimeout(() => { store.toastMsg = ""; }, 2200);
}

function serializePolicy() {
  const lines = [
    "# KHush policy (empty by default; add only user-chosen rules)",
    "# watch=<pkg>[:spec]    spec: ipc | standard | strict | allow[,ipc|standard|strict] | 0xHEX",
    "# hide=<pkg>",
    "# allow=<pkg>",
    "# hidepath=</abs/path>",
  ];
  for (const pkg of Array.from(store.scopeMap.keys()).sort()) {
    const spec = formatWatchSpec(store.scopeMap.get(pkg) || DEFAULT_FLAGS);
    lines.push(spec ? `watch=${pkg}:${spec}` : `watch=${pkg}`);
  }
  for (const pkg of Array.from(store.hideSet).sort()) lines.push(`hide=${pkg}`);
  for (const pkg of Array.from(store.allowSet).sort()) lines.push(`allow=${pkg}`);
  for (const hp of Array.from(store.pathSet).sort()) lines.push(`hidepath=${hp}`);
  return lines.join("\n") + "\n";
}

async function writeFileAtomic(path, text) {
  if (hasIo() && ioWriteText(path, text, true)) return;
  const b64 = textToBase64(text);
  const parent = path.slice(0, path.lastIndexOf("/")) || "/";
  await execOk(
    `mkdir -p '${parent}' && printf '%s' '${b64}' | base64 -d > '${path}.tmp' && chmod 600 '${path}.tmp' && mv -f '${path}.tmp' '${path}'`
  );
}

let syncTimer = null;

export async function refreshStatus() {
  if (!hasBridge()) {
    store.loaded = false;
    store.kv = {};
    return;
  }
  try {
    store.kv = parseKv(await execOk(`'${ctlPath()}' status`));
    store.loaded = true;
    store.enabled = store.kv.enabled === "1";
  } catch (_) {
    store.loaded = false;
    store.kv = {};
  }
}

export async function browseDir(dirPath) {
  const clean = validPath(dirPath) || "/sdcard";
  store.curDir = clean;
  if (!hasBridge()) {
    store.dirEntries = [];
    return;
  }
  const native = ioListSubdirs(clean);
  if (native !== null) {
    store.dirEntries = native;
    return;
  }
  try {
    const out = await execOk(`ls -1F '${clean}/' 2>/dev/null`);
    const list = [];
    for (const raw of out.split(/\r?\n/)) {
      const s = raw.trim();
      if (!s.endsWith("/")) continue;
      const name = s.slice(0, -1);
      if (!name || name.startsWith(".") || (clean === "/sdcard" && name === "Android")) continue;
      const full = validPath(`${clean}/${name}`);
      if (full) list.push({ name, path: full });
    }
    list.sort((a, b) => COLLATOR.compare(a.name, b.name));
    store.dirEntries = list;
  } catch (_) {
    store.dirEntries = [];
  }
}

async function readPolicyText() {
  if (hasIo()) {
    const raw = ioReadText(POLICY_PATH);
    if (raw !== null) return raw;
  }
  return execOk(`'${ctlPath()}' dump-policy`).catch(() => "");
}

export function makePkgEntry(pkg, uid = 0, label = "", isUser = false, workUid = 0) {
  return {
    pkg,
    uid,
    label,
    isUser,
    workUid,
    search: `${label}\0${pkg}\0${uid}`.toLowerCase(),
  };
}

let pendingSystemTargets = [];
let systemInfoPromise = null;
let loadGen = 0;

async function hydratePkgInfosChunked(targets, byPkg, userSet, gen) {
  const BATCH = 20;
  let dirty = false;
  for (let i = 0; i < targets.length; i += BATCH) {
    if (gen !== loadGen) return false;
    const chunk = targets.slice(i, i + BATCH);
    const infos = getPackagesInfo(chunk);
    if (infos) {
      for (const info of infos) {
        const p = validPkg(info?.packageName);
        const cur = p && byPkg.get(p);
        if (!cur || info.error) continue;
        const isUser = info.isSystem === false || cur.isUser;
        if (isUser) userSet.add(p);
        const workUid = typeof info.userId === "number" && info.userId > 0 ? info.userId : cur.workUid;
        const label = info.appLabel ? String(info.appLabel) : cur.label;
        byPkg.set(p, makePkgEntry(p, info.uid || cur.uid, label, isUser, workUid));
        dirty = true;
      }
    }
    if (i + BATCH < targets.length) await yieldMain();
  }
  return dirty;
}

export async function ensureSystemInfoLoaded() {
  if (!pendingSystemTargets.length) return;
  if (systemInfoPromise) return systemInfoPromise;
  const gen = loadGen;
  const targets = pendingSystemTargets;
  pendingSystemTargets = [];
  systemInfoPromise = (async () => {
    const byPkg = new Map(store.pkgIndex);
    const userSet = new Set();
    const dirty = await hydratePkgInfosChunked(targets, byPkg, userSet, gen);
    if (dirty && gen === loadGen) {
      const list = Array.from(byPkg.values());
      list.sort((a, b) => COLLATOR.compare(a.label || a.pkg, b.label || b.pkg));
      store.pkgIndex = byPkg;
      store.packages = list;
    }
  })().finally(() => {
    systemInfoPromise = null;
  });
  return systemInfoPromise;
}

export async function refreshPolicyAndApps() {
  if (!hasBridge()) {
    store.loading = false;
    return;
  }
  store.loadError = "";
  const gen = ++loadGen;
  pendingSystemTargets = [];
  systemInfoPromise = null;

  try {
    const nativeUser = listPackages("user");
    const nativeAll = listPackages("all");

    const [polText, fallbackPkgJson, fallbackUserOut] = await Promise.all([
      readPolicyText(),
      nativeAll ? Promise.resolve("[]") : execOk(`'${ctlPath()}' list-packages`).catch(() => "[]"),
      nativeUser ? Promise.resolve("") : execOk("pm list packages -3 2>/dev/null").catch(() => ""),
      browseDir(store.curDir),
    ]);
    if (gen !== loadGen) return;

    const parsedPol = parsePolicyText(polText);
    replaceMap(store.scopeMap, parsedPol.scope);
    replaceSet(store.hideSet, parsedPol.hide);
    replaceSet(store.allowSet, parsedPol.allow);
    replaceSet(store.pathSet, parsedPol.paths);

    await yieldMain();
    if (gen !== loadGen) return;

    const userSet = new Set();
    if (nativeUser) {
      for (const p of nativeUser) {
        const c = validPkg(p);
        if (c) userSet.add(c);
      }
    } else {
      for (const raw of (fallbackUserOut || "").split(/\r?\n/)) {
        const s = raw.trim();
        if (s.startsWith("package:")) {
          const c = validPkg(s.slice(8));
          if (c) userSet.add(c);
        }
      }
    }

    const activePkgs = new Set();
    for (const [p] of parsedPol.scope) activePkgs.add(p);
    for (const p of parsedPol.hide) activePkgs.add(p);
    for (const p of parsedPol.allow) activePkgs.add(p);

    const byPkg = new Map();
    const eagerTargets = [];
    const lazyTargets = [];
    const hasFilter = userSet.size > 0;
    const pushTarget = (pkg, isUser) => {
      if (!hasFilter || isUser || activePkgs.has(pkg)) eagerTargets.push(pkg);
      else lazyTargets.push(pkg);
    };

    if (nativeAll) {
      for (const p of nativeAll) {
        const c = validPkg(p);
        if (c && !byPkg.has(c)) {
          const isUser = userSet.has(c);
          byPkg.set(c, makePkgEntry(c, 0, "", isUser, 0));
          pushTarget(c, isUser);
        }
      }
    } else {
      const parsed = JSON.parse(fallbackPkgJson || "[]");
      for (const x of (Array.isArray(parsed) ? parsed : [])) {
        const c = validPkg(x?.pkg);
        if (c && !byPkg.has(c)) {
          const isUser = userSet.has(c);
          byPkg.set(c, makePkgEntry(c, x.uid || 0, "", isUser, 0));
          pushTarget(c, isUser);
        }
      }
    }

    await hydratePkgInfosChunked(eagerTargets, byPkg, userSet, gen);
    if (gen !== loadGen) return;

    const list = Array.from(byPkg.values());
    list.sort((a, b) => COLLATOR.compare(a.label || a.pkg, b.label || b.pkg));

    pendingSystemTargets = lazyTargets;
    store.hasUserFilter = userSet.size > 0;
    store.pkgIndex = byPkg;
    store.packages = list;
  } catch (err) {
    store.loadError = err?.message || "Failed to read installed packages";
  } finally {
    if (gen === loadGen) store.loading = false;
  }
}

let syncInFlight = null;
let syncDirty = false;

export async function flushSyncNow() {
  clearTimeout(syncTimer);
  syncTimer = null;
  if (!hasBridge()) {
    store.pendingSync = false;
    return;
  }
  syncDirty = true;
  if (syncInFlight) return syncInFlight;

  syncInFlight = (async () => {
    store.syncing = true;
    try {
      while (syncDirty) {
        syncDirty = false;
        store.pendingSync = false;
        await writeFileAtomic(POLICY_PATH, serializePolicy());
        await execOk(`'${ctlPath()}' reload`);
        await refreshStatus();
      }
    } finally {
      store.syncing = false;
      syncInFlight = null;
    }
  })();
  return syncInFlight;
}

export function syncPolicy() {
  if (!hasBridge()) return;
  store.pendingSync = true;
  clearTimeout(syncTimer);
  syncTimer = setTimeout(async () => {
    try {
      await flushSyncNow();
      notify(t("toast.synced"));
    } catch (err) {
      notify(err.message);
    }
  }, 420);
}

export async function setFilterEnabled(enable) {
  await execOk(`'${ctlPath()}' ${enable ? "enable" : "disable"}`);
  await refreshStatus();
}

export async function recalibrate() {
  await execOk(`sh '${modDir()}/service.sh' --recalibrate`).catch(() => {});
  await refreshStatus();
  if (store.loaded) {
    await execOk(`'${ctlPath()}' calibrate`);
    await refreshStatus();
  }
}

export async function readBootLog() {
  if (!hasBridge()) return "";
  if (hasIo()) {
    const raw = ioReadText("/data/adb/khush/boot.log");
    if (raw !== null) return raw.trim();
  }
  return (await execOk("cat /data/adb/khush/boot.log 2>/dev/null").catch(() => "")).trim();
}

export async function exportBackup() {
  const text = serializePolicy();
  if (hasIo() && ioWriteText(BACKUP_PATH, text, false)) return BACKUP_PATH;
  await execOk(`mkdir -p /sdcard/Download && printf '%s' '${textToBase64(text)}' | base64 -d > '${BACKUP_PATH}'`);
  return BACKUP_PATH;
}

export async function exportBugReport() {
  const out = await execOk(`'${ctlPath()}' bugreport`);
  return out.trim();
}

export async function importBackupText(rawText) {
  const parsed = parsePolicyText(rawText);
  const count = parsed.scope.length + parsed.hide.length + parsed.allow.length + parsed.paths.length;
  if (count === 0) return 0;
  replaceMap(store.scopeMap, parsed.scope);
  replaceSet(store.hideSet, parsed.hide);
  replaceSet(store.allowSet, parsed.allow);
  replaceSet(store.pathSet, parsed.paths);
  await flushSyncNow();
  return count;
}

export async function resetAllRules() {
  store.scopeMap.clear();
  store.hideSet.clear();
  store.allowSet.clear();
  store.pathSet.clear();
  await flushSyncNow();
}
