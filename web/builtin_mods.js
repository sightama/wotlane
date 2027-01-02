// ABOUTME: Mirrors the repo's mods, served with the page (mods/manifest.json from tools/build_web.sh), into <OPFS root>/mods/<mod>/
// ABOUTME: before the game starts, as tools/sync_mods.sh does natively: the same mods digest as a native install, other mods left alone.
'use strict';

const RECORD = 'builtin_mods.json';   // at the OPFS root, outside mods/: a file inside would change the mods digest
const LOCK = 'wotlane-builtin-mods';  // every tab's copy and store of the built-in mods, one at a time

// fn under the page's lock (`locks`: navigator.locks, or null where there is none: then as it comes)
function locked(locks, fn) {
  return locks ? locks.request(LOCK, fn) : fn();
}

async function readRecord(root) {
  try {
    return JSON.parse(await (await (await root.getFileHandle(RECORD)).getFile()).text());
  } catch {
    return { hash: '', mods: [] };
  }
}

async function writeFile(dir, name, bytes) {
  const w = await (await dir.getFileHandle(name, { create: true })).createWritable();
  await w.write(bytes);
  await w.close();
}

async function remove(dir, name) {
  try {
    await dir.removeEntry(name, { recursive: true });
  } catch (e) {
    if (e.name !== 'NotFoundError') throw e;
  }
}

async function exists(root, path) {
  try {
    let dir = await root.getDirectoryHandle('mods');
    const parts = path.split('/');
    for (const part of parts.slice(0, -1)) dir = await dir.getDirectoryHandle(part);
    await dir.getFileHandle(parts[parts.length - 1]);
    return true;
  } catch (e) {
    if (e.name !== 'NotFoundError') throw e;
    return false;
  }
}

async function writeMod(modsDir, path, bytes) {
  const parts = path.split('/');
  let dir = modsDir;
  for (const part of parts.slice(0, -1)) dir = await dir.getDirectoryHandle(part, { create: true });
  await writeFile(dir, parts[parts.length - 1], bytes);
}

// The files the manifest marks afterFirstFrame (mods/web_after_first_frame.txt, tools/web_mods.py: only pictures, which the mods digest
// leaves out) that are not in mods/: an online match stores them after its first frame, or a later start copies them
async function missingTextures(root, manifest) {
  const out = [];
  for (const { path, afterFirstFrame } of manifest.files) if (afterFirstFrame && !(await exists(root, path))) out.push(path);
  return out;
}

// What the copy at the game's start writes, by the record read once: every file when the built-in mods changed (the afterFirstFrame
// ones too unless `defer`), else the afterFirstFrame ones missing from mods/ unless `defer`
async function toCopy(root, record, manifest, defer) {
  if (record.hash !== manifest.hash)
    return manifest.files.filter((f) => !defer || !f.afterFirstFrame).map((f) => f.path);
  return defer ? [] : missingTextures(root, manifest);
}

// root: the OPFS root directory; manifest: { hash, files: [{ path: '<mod>/<...>' }] }; fetchBytes(path) gives a file's bytes.
// defer: an online match, which stores its textures after the fight's first frame. Every byte is downloaded first, outside the page's
// lock, so a failed download touches nothing and another tab's start never waits for it. The lock covers the look at the record and
// the writes, so another tab's copy never runs between them; a tab that already did the work leaves nothing to do. While the folders
// are rewritten the record names no built-in mods (an empty hash) and lists the old and the new ones: a copy cut off in the middle is
// trusted by no build and redone whole at the next start. Returns how many files were copied (0 when the same built-in mods are there)
async function syncBuiltinMods(root, manifest, fetchBytes, { defer = false, locks = globalThis.navigator?.locks ?? null } = {}) {
  const bytes = new Map();
  for (;;) {
    for (const path of await toCopy(root, await readRecord(root), manifest, defer))
      if (!bytes.has(path)) bytes.set(path, await fetchBytes(path));
    const copied = await locked(locks, async () => {
      const record = await readRecord(root);
      const paths = await toCopy(root, record, manifest, defer);
      if (paths.some((path) => !bytes.has(path))) return null;   // another tab recorded other built-in mods meanwhile
      const modsDir = await root.getDirectoryHandle('mods', { create: true });
      if (record.hash !== manifest.hash) {
        const names = [...new Set(manifest.files.map((f) => f.path.split('/')[0]))];
        const all = [...new Set([...record.mods, ...names])];
        await writeFile(root, RECORD, JSON.stringify({ hash: '', mods: all }));
        for (const name of all) await remove(modsDir, name);   // mirrored whole, like rsync --delete
        for (const path of paths) await writeMod(modsDir, path, bytes.get(path));
        await writeFile(root, RECORD, JSON.stringify({ hash: manifest.hash, mods: names }));
      } else for (const path of paths) await writeMod(modsDir, path, bytes.get(path));
      return paths.length;
    });
    if (copied !== null) return copied;
  }
}

// The bytes of every file syncBuiltinMods would copy (an empty Map when the same built-in mods are already there), path -> bytes.
// boot.js starts it while the visitor is still on the front panel, so the copy at the game's start writes from memory instead of
// downloading on the way to the first frame
async function downloadBuiltinMods(root, manifest, fetchBytes, { defer = false } = {}) {
  const bytes = new Map();
  for (const path of await toCopy(root, await readRecord(root), manifest, defer)) bytes.set(path, await fetchBytes(path));
  return bytes;
}

// Writes the textures missing from mods/ while a game runs (an online match, after its first frame), for the next start, and only
// while the same built-in mods are recorded: a copy that did not finish, or another tab's copy of newer ones, never gets files of
// these. Each download runs outside the page's lock, so another tab's start never waits for it; the lock covers the record's look
// right before the write, and the write. Returns how many it wrote
async function storeTextures(root, manifest, fetchBytes, { locks = globalThis.navigator?.locks ?? null } = {}) {
  let stored = 0;
  for (const path of await missingTextures(root, manifest)) {
    if ((await readRecord(root)).hash !== manifest.hash) break;
    const bytes = await fetchBytes(path);
    const wrote = await locked(locks, async () => {
      if ((await readRecord(root)).hash !== manifest.hash) return false;
      await writeMod(await root.getDirectoryHandle('mods', { create: true }), path, bytes);
      return true;
    });
    if (!wrote) break;
    ++stored;
  }
  return stored;
}

const api = { syncBuiltinMods, downloadBuiltinMods, storeTextures, missingTextures };
if (typeof module !== 'undefined' && module.exports) module.exports = api;
else Object.assign(globalThis, { wotmSyncBuiltinMods: syncBuiltinMods, wotmDownloadBuiltinMods: downloadBuiltinMods,
  wotmStoreTextures: storeTextures });
