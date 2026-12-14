// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 Leo Kuroshita (@kurogedelic), Hügelton Instruments
// Local, complete musical archives. Requests name whitelisted objects, never flash addresses.
import { convertProject, needsConversion } from "./projconv.js";
// editor.html's cache-busted import checks this: a module still in the browser's module map from before a
// deploy must not bypass the converters below. Bump it with any change to what this module accepts.
export const BACKUP_MODULE_VERSION = 4.1;
// 8: the FM6 patch bank of 1.0..1.0.2 (listed empty since 1.0.3: a restore of an older archive's bank moves its patches
// into the user presets restored before it); 9: the user presets' FM6 patches (1.0.3);
// 10..13: user-preset banks 2..5 (F5000..F7000 + gap). 32..34 were the retired wavetable slots.
// 40..64: the sequence banks (40 + s*5 + o): s 0..3 the project slots A..D, 4 the live music, o 0..3 the eight
// sequences of track o, 4 the meta object. 65..69: the songs (65 + s), restored after their store's meta.
export const BACKUP_IDS = [0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13,
  ...Array.from({ length: 30 }, (_, i) => 40 + i)];
const BACKUP_IDS_V6 = BACKUP_IDS.filter((id) => id < 65); // the 39 ids of firmware before the songs
const BACKUP_IDS_V5 = BACKUP_IDS.filter((id) => id < 40); // the 14 ids of firmware before the sequence banks
const BACKUP_IDS_V4 = BACKUP_IDS_V5.filter((id) => id < 10);  // before banks 2..5 (no 10..13)
const BACKUP_IDS_V3 = BACKUP_IDS_V4;                                   // alias: 10 objects
const BACKUP_IDS_V2 = BACKUP_IDS_V4.filter((id) => id !== 9);           // 1.0..1.0.2, and their archives
const BACKUP_IDS_V1 = BACKUP_IDS_V2.filter((id) => id !== 8);           // firmware before FM6, and its archives
/* 5.0 and older still LIST the retired wavetable slots; bkManifest drops them, their archives carry only 0..13 */
const BACKUP_IDS_LEGACY = [...BACKUP_IDS_V5, 32, 33, 34];
const idsOf = (n) => [BACKUP_IDS_LEGACY, BACKUP_IDS, BACKUP_IDS_V6, BACKUP_IDS_V5, BACKUP_IDS_V4, BACKUP_IDS_V2, BACKUP_IDS_V1]
  .find((ids) => ids.length === n) || null;
export const BACKUP_CMD = { LIST: 65, GET: 66, PUT: 67 };
const BACKUP_CHUNK = 256;
export const bkU32 = (n) => Array.from({ length: 5 }, (_, i) => (n >>> (i * 7)) & (i === 4 ? 15 : 127));
export const bkR32 = (a, off = 0) => {
  if (a.length < off + 5 || a[off + 4] > 15) throw new Error("Invalid archive number");
  return (a[off] | a[off + 1] << 7 | a[off + 2] << 14 | a[off + 3] << 21 | a[off + 4] << 28) >>> 0;
};
export function bkPack(bytes) {
  const a = [];
  for (let off = 0; off < bytes.length; off += 7) {
    const chunk = bytes.subarray(off, off + 7);
    a.push(chunk.reduce((m, b, i) => m | (b >>> 7) << i, 0), ...chunk.map((b) => b & 127));
  }
  return a;
}
export function bkUnpack(a, size) {
  const out = new Uint8Array(size); let i = 0, j = 0;
  while (j < size) {
    const n = Math.min(7, size - j), mask = a[i++];
    if (mask == null || mask >>> n) throw new Error("Invalid archive bytes");
    for (let k = 0; k < n; k++) {
      if (a[i] == null || a[i] > 127) throw new Error("Short archive chunk");
      out[j++] = a[i++] | (mask >>> k & 1) << 7;
    }
  }
  if (i !== a.length) throw new Error("Trailing archive bytes");
  return out;
}
/* the backup archives' CRC-32. Table-driven, like editor.html's crc32, which the editor's
   protocol block cannot import: web/test_web.mjs evaluates that block on its own. web/test_crc.mjs checks the two
   agree, so the pairs below stay one checksum. */
const CRC_TABLE = (() => {
  const t = new Uint32Array(256);
  for (let n = 0; n < 256; n++) { let c = n; for (let k = 0; k < 8; k++) c = c & 1 ? 0xEDB88320 ^ (c >>> 1) : c >>> 1; t[n] = c >>> 0; }
  return t;
})();
export function bkCrc(bytes) {
  let c = 0xFFFFFFFF;
  for (let i = 0; i < bytes.length; i++) c = CRC_TABLE[(c ^ bytes[i]) & 0xFF] ^ (c >>> 8);
  return (c ^ 0xFFFFFFFF) >>> 0;
}
function bkCheck(rc) {
  if (rc) throw new Error(({ 1: "Invalid archive object", 2: "Archive data failed validation", 3: "Stop playback first", 4: "Flash write failed", 5: "Start a fresh backup" })[rc] || `Archive error ${rc}`);
}
/* The device's LIST reply as {id, size, crc}. A device on 5.0 or older also lists the retired wavetable slots
   (32..34), up to 80 KiB each: they are left out here, before the size check, and never fetched. */
export function bkManifest(a) {
  if (a[0] !== 1) throw new Error("Unsupported archive protocol");
  bkCheck(a[1]);
  const ids = idsOf(a[2]);
  if (!ids || a.length !== 3 + a[2] * 11) throw new Error("Incomplete archive manifest");
  return ids.flatMap((id, i) => {
    const p = 3 + i * 11;
    if (a[p] !== id) throw new Error("Unexpected archive object");
    if (id >= 32 && id <= 34) return [];
    const size = bkR32(a, p + 1), crc = bkR32(a, p + 6);
    if (size > BK_OBJ_MAX || (!size && crc)) throw new Error("Archive object too large");
    return [{ id, size, crc }];
  });
}
const bkBase64 = (bytes) => { let s = ""; for (const b of bytes) s += String.fromCharCode(b); return btoa(s); };
const isProjectId = (id) => id >= 2 && id <= 5;
const isBankId = (id) => id >= 40 && id <= 69;
/* one listed object's bytes, in BACKUP_CHUNK pieces; onChunk(size) after each */
async function fetchObject(request, o, onChunk = () => {}) {
  const bytes = new Uint8Array(o.size);
  for (let off = 0; off < o.size; off += BACKUP_CHUNK) {
    const size = Math.min(BACKUP_CHUNK, o.size - off);
    const a = await request([BACKUP_CMD.GET, [o.id, ...bkU32(off), size & 127, size >>> 7]], { timeout: 1000, retries: 1 });
    bkCheck(a[1]);
    if (a[0] !== o.id || bkR32(a, 2) !== off || (a[7] | a[8] << 7) !== size) throw new Error("Unexpected backup reply");
    bytes.set(bkUnpack(a.slice(9), size), off);
    onChunk(size);
  }
  if (bkCrc(bytes) !== o.crc) throw new Error("The device changed during backup. Try again while stopped.");
  return bytes;
}
/* the sizes the device's archive accepts (editor_backup.c proj_store_len): FUN7..FUN21. Older FUN1..FUN6
   objects are converted to FUN19 before they are written, so they turn into one of these too. */
const DEVICE_PROJECT_SIZES = [4864, 4096, 3840, 3648, 3584, 3388];
/* the largest object: a FUN21 project (project.c PROJ_STORE_SIZE) */
const BK_OBJ_MAX = 4864;
/* Every object checked, no conversion: capture keeps the bytes the device holds; restore converts them.
   An older archive's retired wavetable slots (ids 32..34) are dropped, so the rest still restores. */
function parseBackup(file) {
  if (typeof file === "string") file = JSON.parse(file);
  if (file && Array.isArray(file.objects))
    file = { ...file, objects: file.objects.filter((o) => !o || !(o.id >= 32 && o.id <= 34)) };
  const ids = file && Array.isArray(file.objects) ? idsOf(file.objects.length) : null;
  if (!file || file.format !== "felucca-backup" || file.version !== 1 || !ids)
    throw new Error("Not a complete Felucca backup");
  const objects = file.objects.map((o, i) => {
    if (!o || o.id !== ids[i] || !Number.isInteger(o.size) || o.size < 0 || o.size > BK_OBJ_MAX ||
        !Number.isInteger(o.crc) || o.crc < 0 || o.crc > 0xffffffff || typeof o.data !== "string" ||
        o.data.length !== 4 * Math.ceil(o.size / 3) || !/^(?:[A-Za-z0-9+/]{4})*(?:[A-Za-z0-9+/]{2}==|[A-Za-z0-9+/]{3}=)?$/.test(o.data))
      throw new Error("Invalid backup object");
    const bytes = Uint8Array.from(atob(o.data), (c) => c.charCodeAt(0));
    if (bytes.length !== o.size || bkCrc(bytes) !== o.crc) throw new Error("Backup checksum mismatch");
    if (isProjectId(o.id) && o.size) {
      const project = projRecord(bytes), want = PROJECT_MAGIC[project.length], magic = projMagic(bytes);
      if (!want || !want.includes(magic))
        throw new Error(`Project slot ${String.fromCharCode(65 + o.id - 2)}: not a Felucca project ` +
          `(${bytes.length} B, magic 0x${magic.toString(16).padStart(8, "0")})`);
      if (!needsConversion(project) && !DEVICE_PROJECT_SIZES.includes(project.length)) throw new Error("Unexpected project size");
    }
    return { ...o, bytes };
  });
  if (!objects[0].size || !objects[1].size) throw new Error("Backup is missing the current music or settings");
  return { ...file, objects };
}
/* An archive ready to restore: every project object (ids 2..5) passes through the editor's converter, so a
   FUN1..FUN6 image or a DIGITAL track becomes the FUN19 wire the device takes. digital: the editor's
   DIGITAL -> FM6 converter (fm1backup's readProject). Anything unconvertible is refused here, before a PUT. */
export function readBackup(file, digital) {
  const archive = parseBackup(file);
  const objects = archive.objects.map((o) => {
    if (!isProjectId(o.id) || !o.size) return o;
    let project;
    try { project = readProject({ format: "felucca-project", version: 1, slot: o.id - 2,
      size: o.size, crc: o.crc, data: o.data }, digital); }
    catch (e) { throw new Error(`Project slot ${String.fromCharCode(65 + o.id - 2)}: ${e.message}`); }
    if (!DEVICE_PROJECT_SIZES.includes(project.size)) throw new Error("Unexpected project size");
    /* readProject reports the record's own size: a retained 4096 B / 4864 B slot restores as its shorter record. */
    return { ...o, size: project.size, crc: project.crc, bytes: project.bytes, data: project.data, converted: project.converted };
  });
  return { ...archive, objects };
}
/* The archive's firmware against the device's: null when either version is unknown or they match. */
export function firmwareMismatch(archive, firmware) {
  const from = archive && typeof archive.firmware === "string" ? archive.firmware : "";
  const to = typeof firmware === "string" ? firmware : "";
  return from && to && from !== to ? { from, to } : null;
}
export async function captureBackup(request, firmware, onProgress = () => {}) {
  const manifest = bkManifest(await request([BACKUP_CMD.LIST, []], { timeout: 3000, retries: 0 }));
  const objects = [], total = manifest.reduce((n, o) => n + o.size, 0); let done = 0;
  for (const o of manifest) {
    const bytes = await fetchObject(request, o, (n) => { done += n; onProgress(done, total); });
    const obj = { ...o, data: bkBase64(bytes) };
    if (isProjectId(o.id)) obj.name = projectName(bytes);   /* the slot's A..D name, read back by an editor */
    objects.push(obj);
  }
  const file = { format: "felucca-backup", version: 1, firmware, created: new Date().toISOString(), objects };
  parseBackup(file); return file;    // (raw bytes: the file keeps what the device held; restore converts)
}
/* opts: {firmware, confirmMismatch}. When the archive names another firmware, confirmMismatch({from, to}) is
   asked before the first request; a decline returns null and writes nothing. */
export async function restoreBackup(request, file, onProgress = () => {}, digital, opts = {}) {
  // Validate and convert every object before the first destructive request.
  const archive = readBackup(file, digital);
  const mismatch = firmwareMismatch(archive, opts.firmware);
  if (mismatch && !(opts.confirmMismatch && opts.confirmMismatch(mismatch))) return null;
  const total = archive.objects.reduce((n, o) => n + o.size, 0); let done = 0;
  const ask = async (r, o = {}) => request(r, { timeout: 4000, retries: 0, ...o });
  const put = async (args) => { const a = await ask([BACKUP_CMD.PUT, args]); bkCheck(a[2]); return a; };
  // The ids the device lists: older firmware lists 14 (9, 8, ...) and must never be sent a bank object.
  let listed = null;
  try { listed = new Set(bkManifest(await ask([BACKUP_CMD.LIST, []], { timeout: 3000 })).map((o) => o.id)); } catch {}
  // Ascending ids: the live record (0) before the live bank's meta (64), which reloads that bank into RAM.
  for (const o of [...archive.objects].sort((a, b) => a.id - b.id)) {
    if (listed && !listed.has(o.id)) { done += o.size; onProgress(done, total); continue; }
    if (o.id === 9 || (o.id >= 10 && o.id <= 13) || isBankId(o.id)) { // older firmware: id 9 (before 1.0.3), 10..13 (before six banks), no banks
      const a = await ask([BACKUP_CMD.PUT, [0, o.id, ...bkU32(o.size), ...bkU32(o.crc)]]);
      if (a[2] === 1) { done += o.size; onProgress(done, total); continue; }
      bkCheck(a[2]);
    } else await put([0, o.id, ...bkU32(o.size), ...bkU32(o.crc)]);
    try {
      for (let off = 0; off < o.size; off += BACKUP_CHUNK) {
        const chunk = o.bytes.subarray(off, off + BACKUP_CHUNK);
        await put([1, o.id, ...bkU32(off), ...bkPack(chunk)]);
        done += chunk.length; onProgress(done, total);
      }
      await put([2, o.id]);
    } catch (e) { await put([3, o.id]).catch(() => {}); throw e; }
  }
  return { ...archive, skipped: [] };
}

/* One PROJECT slot (backup ids 2..5) as its own file. Uses LIST/GET/PUT only; other slots stay. */
const PROJECT_MAGIC = {
  688: [0x46554e31], 2552: [0x46554e32], 2584: [0x46554e33], 2680: [0x46554e34],
  3352: [0x46554e35], 3388: [0x46554e36, 0x46554e37], 3584: [0x46554e38], 3648: [0x46554e39],
  3840: [0x46554e41, 0x46554e42, 0x46554e43, 0x46554e44, 0x46554e45, 0x46554e46,
    0x474e5546, 0x484e5546, 0x494e5546, 0x4a4e5546],
  4096: [0x4b4e5546],                                 /* FUN20 "FUNK" */
  4864: [0x4c4e5546],                                 /* FUN21 "FUNL" */
};
const projId = (slot) => {
  if (!Number.isInteger(slot) || slot < 0 || slot > 3) throw new Error("Project slot must be 0..3");
  return 2 + slot;
};
const projMagic = (bytes) => (bytes[0] | bytes[1] << 8 | bytes[2] << 16 | bytes[3] << 24) >>> 0;
/* project.c proj_import_any: a 4096 B or 4864 B slot may hold an older, shorter record, and header word 1 is
   that record's own size. Every project check uses this view, never the slot's whole length. */
const projRecord = (bytes) => {
  if (bytes.length !== 4096 && bytes.length !== 4864) return bytes;
  const own = (bytes[4] | bytes[5] << 8 | bytes[6] << 16 | bytes[7] << 24) >>> 0;
  return own >= 8 && own < bytes.length ? bytes.slice(0, own) : bytes;
};
export function projectName(bytes) {
  if (!bytes) return "";
  const record = projRecord(bytes);
  if (!(record.length in PROJECT_MAGIC)) return "";
  let s = "";
  for (let i = record.length - 16; i < record.length - 4; i++) {
    const c = record[i];
    if (!c) break;
    if (c < 32 || c > 126) return "";
    s += String.fromCharCode(c);
  }
  return s.trim();
}
function checkProjectBytes(bytes) {
  const record = projRecord(bytes), want = PROJECT_MAGIC[record.length];
  if (!want || !want.includes(projMagic(record))) throw new Error("Not a Felucca project");
  return record;
}
/* A project file's own sequence banks: five objects, 40 + slot*5 .. +4, then its song, 65 + slot (editor_backup.c).
   A file of the older kinds has none (record only) or no song (five). The payloads are opaque to the editor: the
   device validates them on commit. */
const BANK_OBJ_MAX = 3840;                              /* storage.c ST_PAYLOAD_SECTOR */
const bankIds = (slot) => [0, 1, 2, 3, 4].map((k) => 40 + slot * 5 + k).concat(65 + slot);
function readBank(bank, slot) {
  if (bank == null || (Array.isArray(bank) && !bank.length)) return [];
  if (!Array.isArray(bank) || (bank.length !== 5 && bank.length !== 6)) throw new Error("Not a Felucca project bank");
  return bank.map((o, i) => {
    if (!o || o.id !== bankIds(slot)[i] || !Number.isInteger(o.size) || o.size < 0 || o.size > BANK_OBJ_MAX ||
        !Number.isInteger(o.crc) || o.crc < 0 || o.crc > 0xffffffff || typeof o.data !== "string" ||
        o.data.length !== 4 * Math.ceil(o.size / 3) || !/^(?:[A-Za-z0-9+/]{4})*(?:[A-Za-z0-9+/]{2}==|[A-Za-z0-9+/]{3}=)?$/.test(o.data))
      throw new Error("Invalid project bank object");
    const bytes = Uint8Array.from(atob(o.data), (c) => c.charCodeAt(0));
    if (bytes.length !== o.size || bkCrc(bytes) !== o.crc) throw new Error("Project bank checksum mismatch");
    return { ...o, bytes };
  });
}
/* digital: the editor's DIGITAL -> FM6 converter, needed only for a project that still holds such a track.
   An old format (FUN1..FUN6) or a DIGITAL track is converted here; the bytes returned are the FUN19 wire. */
export function readProject(file, digital) {
  if (typeof file === "string") file = JSON.parse(file);
  /* one entry point, the transport's size / CRC always checked: file.bytes is never trusted on its own */
  if (!file || file.format !== "felucca-project" || file.version !== 1 ||
      !Number.isInteger(file.size) || !(file.size in PROJECT_MAGIC) ||
      !Number.isInteger(file.crc) || file.crc < 0 || file.crc > 0xffffffff ||
      typeof file.data !== "string" ||
      file.data.length !== 4 * Math.ceil(file.size / 3) ||
      !/^(?:[A-Za-z0-9+/]{4})*(?:[A-Za-z0-9+/]{2}==|[A-Za-z0-9+/]{3}=)?$/.test(file.data))
    throw new Error("Not a Felucca project file");
  let bytes = Uint8Array.from(atob(file.data), (c) => c.charCodeAt(0));
  if (bytes.length !== file.size || bkCrc(bytes) !== file.crc) throw new Error("Project checksum mismatch");
  bytes = checkProjectBytes(bytes);
  const converted = needsConversion(bytes);
  if (converted) bytes = convertProject(bytes, digital);
  const slot = Number.isInteger(file.slot) && file.slot >= 0 && file.slot <= 3 ? file.slot : 0;
  const size = bytes.length, crc = bkCrc(bytes);
  return { ...file, slot, size, crc, bytes, data: bkBase64(bytes), name: projectName(bytes), converted,
    bank: readBank(file.bank, slot) };
}
export async function captureProject(request, slot, firmware, onProgress = () => {}, digital) {
  const id = projId(slot);
  const manifest = bkManifest(await request([BACKUP_CMD.LIST, []], { timeout: 3000, retries: 0 }));
  const o = manifest.find((x) => x.id === id);
  if (!o) throw new Error("Project slot missing from archive list");
  if (!o.size) throw new Error("Empty project slot");
  if (!(o.size in PROJECT_MAGIC)) throw new Error("Unexpected project size");
  let done = 0;
  const bytes = await fetchObject(request, o, (n) => { done += n; onProgress(done, o.size); });
  checkProjectBytes(bytes);
  const bank = [], ids = bankIds(slot);
  /* The slot's five sequence banks and its song travel with it when the device lists them (older firmware lists
     the banks only, or neither: the file then has what it lists, as before). */
  if (ids.slice(0, 5).every((id) => manifest.some((x) => x.id === id))) {
    for (const id of ids) {
      const b = manifest.find((x) => x.id === id);
      if (b) bank.push({ id: b.id, size: b.size, crc: b.crc, data: bkBase64(await fetchObject(request, b)) });
    }
  }
  const file = {
    format: "felucca-project", version: 1, firmware, created: new Date().toISOString(),
    slot, size: o.size, crc: o.crc, data: bkBase64(bytes), ...(bank.length ? { bank } : {}),
  };
  readProject(file, digital);
  return file;
}
export async function restoreProject(request, file, slot, onProgress = () => {}, digital) {
  const project = readProject(file, digital);
  const id = projId(slot);
  const ask = async (r, o = {}) => request(r, { timeout: 4000, retries: 0, ...o });
  const put = async (args) => { const a = await ask([BACKUP_CMD.PUT, args]); bkCheck(a[2]); return a; };
  await put([0, id, ...bkU32(project.size), ...bkU32(project.crc)]);
  try {
    for (let off = 0; off < project.size; off += BACKUP_CHUNK) {
      const chunk = project.bytes.subarray(off, off + BACKUP_CHUNK);
      await put([1, id, ...bkU32(off), ...bkPack(chunk)]);
      onProgress(off + chunk.length, project.size);
    }
    await put([2, id]);
  } catch (e) { await put([3, id]).catch(() => {}); throw e; }
  /* The slot's five sequence banks and its song after its record; a file of the older kinds has none or no song, and
     the device itself drops the slot's old bank when the record commits (and its old song when the meta does). */
  const bank = project.bank || [];
  let listed = null;
  if (bank.length) {
    try { listed = new Set(bkManifest(await ask([BACKUP_CMD.LIST, []], { timeout: 3000 })).map((o) => o.id)); } catch {}
  }
  for (let i = 0; i < bank.length; i++) {
    const b = bank[i], bid = bankIds(slot)[i];
    if (listed && !listed.has(bid)) continue;
    const a = await ask([BACKUP_CMD.PUT, [0, bid, ...bkU32(b.size), ...bkU32(b.crc)]]);
    if (a[2] === 1) continue;                 /* (an older device: no bank ids) */
    bkCheck(a[2]);
    try {
      for (let off = 0; off < b.size; off += BACKUP_CHUNK)
        await put([1, bid, ...bkU32(off), ...bkPack(b.bytes.subarray(off, off + BACKUP_CHUNK))]);
      await put([2, bid]);
    } catch (e) { await put([3, bid]).catch(() => {}); throw e; }
  }
  return project;
}

// Installer connection: no editor page or watcher owns this input simultaneously.
export class BackupConnection {
  constructor(input, output) {
    this.input = input; this.output = output; this.pending = null;
    input.onmidimessage = (e) => {
      const d = e.data;
      if (d.length < 6 || d[0] !== 240 || d[1] !== 125 || d[2] !== 70 || d[3] !== 76 || d.at(-1) !== 247) return;
      if (this.pending?.cmd === d[4]) { const p = this.pending; this.pending = null; clearTimeout(p.timer); p.resolve(Array.from(d.slice(5, -1))); }
    };
  }
  async request([cmd, args], opt = {}) {
    if (this.pending || this.closed || this.input.state === "disconnected" || this.output.state === "disconnected") throw new Error("Backup connection closed or busy");
    return new Promise((resolve, reject) => {
      const timer = setTimeout(() => { this.pending = null; reject(new Error("Backup timed out. Keep the FM-1 connected and stopped.")); }, opt.timeout || 1200);
      this.pending = { cmd, timer, resolve, reject };
      try { this.output.send([240, 125, 70, 76, cmd, ...args, 247]); }
      catch (e) { clearTimeout(timer); this.pending = null; reject(e); }
    });
  }
  close() {
    this.closed = true; this.input.onmidimessage = null;
    if (this.pending) { const p = this.pending; this.pending = null; clearTimeout(p.timer); p.reject(new Error("Backup connection closed")); }
  }
}
