/* SPDX-License-Identifier: GPL-3.0-or-later */
let cbSeq = 0;
const ENC = new TextEncoder();
const DEC = new TextDecoder("utf-8");

export const hasBridge = () => typeof window.ksu?.exec === "function";
const hasPm = () => typeof window.ksu?.pm === "function";
export const hasIo = () => typeof window.ksu?.io === "function";

export function apiSummary() {
  const parts = [];
  if (hasPm()) {
    try { parts.push(`pm v${window.ksu.pm().version()}`); } catch (_) { parts.push("pm"); }
  }
  if (hasIo()) {
    try { parts.push(`io v${window.ksu.io().version()}`); } catch (_) { parts.push("io"); }
  }
  if (typeof window.ksu?.moduleInfo === "function") parts.push("moduleInfo");
  return parts.length ? parts.join(" · ") : (hasBridge() ? "exec" : "preview");
}

export function enableEdgeToEdge(enable = true) {
  try { window.ksu?.enableEdgeToEdge?.(Boolean(enable)); } catch (_) {}
}

export function getModuleInfo() {
  try {
    if (typeof window.ksu?.moduleInfo === "function") {
      const p = JSON.parse(window.ksu.moduleInfo());
      if (p && typeof p === "object") return p;
    }
  } catch (_) {}
  return null;
}

export function exec(command, options = {}) {
  return new Promise((resolve, reject) => {
    if (!hasBridge()) return reject(new Error("KernelSU bridge unavailable"));
    const name = `khush_cb_${Date.now().toString(36)}_${cbSeq++}`;
    window[name] = (errno, stdout, stderr) => {
      delete window[name];
      resolve({ errno, stdout: stdout || "", stderr: stderr || "" });
    };
    try {
      window.ksu.exec(command, JSON.stringify(options), name);
    } catch (err) {
      delete window[name];
      reject(err);
    }
  });
}

export async function execOk(command, options) {
  const { errno, stdout, stderr } = await exec(command, options);
  if (errno !== 0) throw new Error((stderr || stdout || `exit ${errno}`).trim());
  return stdout;
}

export function nativeToast(message) {
  try {
    if (typeof window.ksu?.toast === "function") {
      window.ksu.toast(String(message));
      return true;
    }
  } catch (_) {}
  return false;
}

export function listPackages(type) {
  try {
    const raw = hasPm() ? window.ksu.pm().listPackages(type) : window.ksu?.listPackages?.(type);
    const res = raw ? JSON.parse(raw) : null;
    if (Array.isArray(res) && res.length > 0) return res;
  } catch (_) {}
  return null;
}

export function getPackagesInfo(pkgNames) {
  if (!Array.isArray(pkgNames) || !pkgNames.length) return null;
  try {
    const payload = JSON.stringify(pkgNames);
    const raw = hasPm() ? window.ksu.pm().getPackagesInfo(payload) : window.ksu?.getPackagesInfo?.(payload);
    const res = raw ? JSON.parse(raw) : null;
    if (Array.isArray(res)) return res;
  } catch (_) {}
  return null;
}

export function bytesToBase64(bytes) {
  let bin = "";
  for (let i = 0; i < bytes.length; i += 0x8000) {
    bin += String.fromCharCode(...bytes.subarray(i, i + 0x8000));
  }
  return btoa(bin);
}

export function textToBase64(text) {
  return bytesToBase64(ENC.encode(text));
}

function base64ToBytes(b64) {
  const bin = atob(b64);
  const out = new Uint8Array(bin.length);
  for (let i = 0; i < bin.length; i++) out[i] = bin.charCodeAt(i);
  return out;
}

export function ioReadText(path) {
  if (!hasIo()) return null;
  try {
    const io = window.ksu.io();
    const f = io.File(path);
    if (!f.exists() || !f.isFile()) return null;
    const reader = io.FileInputStream();
    const id = reader.open(path);
    if (!id) return null;
    const parts = [];
    let total = 0;
    try {
      for (let chunk; (chunk = reader.read(id)) !== "";) {
        const bytes = base64ToBytes(chunk);
        parts.push(bytes);
        total += bytes.length;
      }
    } finally {
      reader.close(id);
    }
    const merged = new Uint8Array(total);
    let off = 0;
    for (const p of parts) {
      merged.set(p, off);
      off += p.length;
    }
    return DEC.decode(merged);
  } catch (_) {
    return null;
  }
}

export function ioWriteText(path, text, atomic = true) {
  if (!hasIo()) return false;
  try {
    const io = window.ksu.io();
    const target = atomic ? `${path}.tmp` : path;
    const parent = io.File(target).getParent();
    if (parent) {
      const pf = io.File(parent);
      if (!pf.exists()) pf.mkdirs();
    }
    const writer = io.FileOutputStream();
    const id = writer.open(target, false);
    if (!id) return false;
    try {
      const bytes = ENC.encode(text);
      for (let i = 0; i < bytes.length; i += 6144) {
        if (!writer.write(id, bytesToBase64(bytes.subarray(i, i + 6144)))) return false;
      }
      writer.flush(id);
    } finally {
      writer.close(id);
    }
    if (atomic && !io.File(target).renameTo(path)) {
      io.File(target).delete();
      return false;
    }
    return true;
  } catch (_) {
    return false;
  }
}

export function ioListSubdirs(dirPath) {
  if (!hasIo()) return null;
  try {
    const io = window.ksu.io();
    const prefix = dirPath.endsWith("/") ? dirPath.slice(0, -1) : dirPath;
    const realPath = prefix === "/sdcard" ? "/storage/emulated/0" : prefix;
    const root = io.File(realPath);
    if (!root.exists() || !root.isDirectory()) return null;
    const names = JSON.parse(root.list() || "[]");
    if (!Array.isArray(names)) return null;
    const dirs = [];
    for (const name of names) {
      if (!name || name.startsWith(".") || (prefix === "/sdcard" && name === "Android")) continue;
      if (io.File(`${realPath}/${name}`).isDirectory()) dirs.push({ name, path: `${prefix}/${name}` });
    }
    if (!dirs.length && prefix === "/sdcard") return null;
    dirs.sort((a, b) => a.name.localeCompare(b.name));
    return dirs;
  } catch (_) {
    return null;
  }
}
