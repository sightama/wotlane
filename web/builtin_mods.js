// ABOUTME: Mirrors the repo's mods, served with the page (mods/manifest.json from tools/build_web.sh), into <OPFS root>/mods/<mod>/
// ABOUTME: before the game starts, as tools/sync_mods.sh does natively: the same mods digest as a native install, other mods left alone.
'use strict';

const RECORD = 'builtin_mods.json';   // at the OPFS root, outside mods/: a file inside would change the mods digest

// A PNG texture's name, as native/wotm_mods.hpp textureName reads it: "<file>[_rtx]_t<number>[_sempaleta].png", any case. A name
// with other than ASCII is never one here (the two upper-casings could differ): such a file is copied before the game like any other
function textureName(file) {
  if (/[^\x00-\x7f]/.test(file)) return false;
  let n = file.toUpperCase();
  if (n.length < 7 || !n.endsWith('.PNG')) return false;
  n = n.slice(0, -4);
  if (n.length > 10 && n.endsWith('_SEMPALETA')) n = n.slice(0, -10);
  const t = n.lastIndexOf('_T');
  if (t <= 0 || t + 2 >= n.length) return false;
  let v = 0;
  for (const c of n.slice(t + 2)) {
    if (c < '0' || c > '9' || v > 99999) return false;
    v = v * 10 + (c.charCodeAt(0) - 48);
  }
  let stem = n.slice(0, t);
  if (stem.length > 4 && stem.endsWith('_RTX')) stem = stem.slice(0, -4);
  return stem.length > 0;
}

// path: "<mod>/<path in the mod>". A file that only changes the picture (native isTextureFile): a texture name outside the folders the
// game reads another way. The mods digest leaves it out, so an online match can start without it
function isTextureFile(path) {
  const slash = path.indexOf('/');
  if (slash <= 0) return false;
  const inMod = path.slice(slash + 1);
  if (/^(skins|monsters|stages|levels|props)\//i.test(inMod)) return false;
  return textureName(inMod.slice(inMod.lastIndexOf('/') + 1));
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

// The manifest's textures that are not in mods/ (an online match stores them after its first frame, or a later start copies them)
async function missingTextures(root, manifest) {
  const out = [];
  for (const { path } of manifest.files) if (isTextureFile(path) && !(await exists(root, path))) out.push(path);
  return out;
}

// What the copy at the game's start writes: every file when the built-in mods changed (textures too unless `defer`), else the
// textures missing from mods/ unless `defer`
async function toCopy(root, manifest, defer) {
  if ((await readRecord(root)).hash !== manifest.hash)
    return manifest.files.map((f) => f.path).filter((path) => !defer || !isTextureFile(path));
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

const api = { syncBuiltinMods, downloadBuiltinMods, storeTextures, isTextureFile, missingTextures };
if (typeof module !== 'undefined' && module.exports) module.exports = api;
else Object.assign(globalThis, { wotmSyncBuiltinMods: syncBuiltinMods, wotmDownloadBuiltinMods: downloadBuiltinMods,
  wotmStoreTextures: storeTextures });
