// ABOUTME: Mirrors the repo's mods, served with the page (mods/manifest.json from tools/build_web.sh), into <OPFS root>/mods/<mod>/
// ABOUTME: before the game starts, as tools/sync_mods.sh does natively: the same mods digest as a native install, other mods left alone.
'use strict';

const RECORD = 'builtin_mods.json';   // at the OPFS root, outside mods/: a file inside would change the mods digest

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

// What the copy at the game's start writes: every file when the built-in mods changed (the afterFirstFrame ones too unless `defer`),
// else the afterFirstFrame ones missing from mods/ unless `defer`
async function toCopy(root, manifest, defer) {
  if ((await readRecord(root)).hash !== manifest.hash)
    return manifest.files.filter((f) => !defer || !f.afterFirstFrame).map((f) => f.path);
  return defer ? [] : missingTextures(root, manifest);
}

// root: the OPFS root directory; manifest: { hash, files: [{ path: '<mod>/<...>' }] }; fetchBytes(path) gives a file's bytes.
// defer: an online match, which stores its textures after the fight's first frame. Returns how many files were copied
// (0 when the same built-in mods are already there)
async function syncBuiltinMods(root, manifest, fetchBytes, { defer = false } = {}) {
  const record = await readRecord(root);
  const paths = await toCopy(root, manifest, defer);
  const modsDir = await root.getDirectoryHandle('mods', { create: true });
  if (record.hash !== manifest.hash) {
    const names = [...new Set(manifest.files.map((f) => f.path.split('/')[0]))];
    for (const name of new Set([...record.mods, ...names])) await remove(modsDir, name);   // mirrored whole, like rsync --delete
    for (const path of paths) await writeMod(modsDir, path, await fetchBytes(path));
    await writeFile(root, RECORD, JSON.stringify({ hash: manifest.hash, mods: names }));
  } else for (const path of paths) await writeMod(modsDir, path, await fetchBytes(path));
  return paths.length;
}

// The bytes of every file syncBuiltinMods would copy (an empty Map when the same built-in mods are already there), path -> bytes.
// boot.js starts it while the visitor is still on the front panel, so the copy at the game's start writes from memory instead of
// downloading on the way to the first frame
async function downloadBuiltinMods(root, manifest, fetchBytes, { defer = false } = {}) {
  const bytes = new Map();
  for (const path of await toCopy(root, manifest, defer)) bytes.set(path, await fetchBytes(path));
  return bytes;
}

// Writes the textures missing from mods/ while a game runs (an online match, after its first frame), for the next start: only when
// the same built-in mods are recorded, so a copy that did not finish never has the running game's mods removed. Returns how many
async function storeTextures(root, manifest, fetchBytes) {
  if ((await readRecord(root)).hash !== manifest.hash) return 0;
  const modsDir = await root.getDirectoryHandle('mods', { create: true });
  const paths = await missingTextures(root, manifest);
  for (const path of paths) await writeMod(modsDir, path, await fetchBytes(path));
  return paths.length;
}

const api = { syncBuiltinMods, downloadBuiltinMods, storeTextures, missingTextures };
if (typeof module !== 'undefined' && module.exports) module.exports = api;
else Object.assign(globalThis, { wotmSyncBuiltinMods: syncBuiltinMods, wotmDownloadBuiltinMods: downloadBuiltinMods,
  wotmStoreTextures: storeTextures });
