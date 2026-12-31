// ABOUTME: Tests for web/builtin_mods.js: the repo's mods served with the page are mirrored into <OPFS root>/mods/<mod>/ like
// ABOUTME: tools/sync_mods.sh does natively (other mods left alone), and only when they changed. Run: node --test web/
import { test } from 'node:test';
import assert from 'node:assert/strict';
import { createRequire } from 'node:module';

const { syncBuiltinMods, downloadBuiltinMods, storeTextures } = createRequire(import.meta.url)('./builtin_mods.js');

// an in-memory stand-in for the parts of the OPFS directory API the module uses
class Dir {
  constructor() { this.dirs = new Map(); this.files = new Map(); }
  async getDirectoryHandle(name, { create = false } = {}) {
    if (!this.dirs.has(name)) {
      if (!create) throw Object.assign(new Error('not found'), { name: 'NotFoundError' });
      this.dirs.set(name, new Dir());
    }
    return this.dirs.get(name);
  }
  async getFileHandle(name, { create = false } = {}) {
    if (!this.files.has(name) && !create) throw Object.assign(new Error('not found'), { name: 'NotFoundError' });
    const dir = this;
    return {
      async getFile() { return { text: async () => new TextDecoder().decode(dir.files.get(name)) }; },
      async createWritable() {
        const parts = [];
        return { write: async (d) => parts.push(typeof d === 'string' ? new TextEncoder().encode(d) : new Uint8Array(d)),
          close: async () => dir.files.set(name, Buffer.concat(parts)) };
      },
    };
  }
  async removeEntry(name) {
    if (!this.dirs.delete(name) && !this.files.delete(name)) throw Object.assign(new Error('not found'), { name: 'NotFoundError' });
  }
  // every file under this folder as "a/b/c" -> text
  list(prefix = '') {
    const out = {};
    for (const [n, d] of this.dirs) Object.assign(out, d.list(prefix + n + '/'));
    for (const [n, b] of this.files) out[prefix + n] = new TextDecoder().decode(b);
    return out;
  }
}

// the dist's manifest: the files tools/web_mods.py marks afterFirstFrame (mods/web_after_first_frame.txt) in `later`
const LATER = new Set(['recompiled_logo/SHELL/shell_t0140.png', 'recompiled_logo/SHELL/SHELL_RTX_T0012.PNG']);
const manifest = (hash, files) => ({ hash, files: Object.keys(files).map((path) => (LATER.has(path) ? { path, afterFirstFrame: true } : { path })) });
const server = (files) => {
  const fetched = [];
  const fetchBytes = async (path) => { fetched.push(path); return new TextEncoder().encode(files[path]); };
  return { fetched, fetchBytes };
};
const FILES = { 'Goliath Prime/monsters/goliath/monster.json': '{"g":1}', 'Cerebulon/monsters/jelly/monster.json': '{"j":1}' };

test('copies every built-in mod file into mods/, keeping the folders', async () => {
  const root = new Dir();
  const { fetchBytes } = server(FILES);
  assert.equal(await syncBuiltinMods(root, manifest('h1', FILES), fetchBytes), 2);
  const mods = (await root.getDirectoryHandle('mods')).list();
  assert.deepEqual(mods, FILES);
});

test('does nothing when the same built-in mods are already there', async () => {
  const root = new Dir();
  await syncBuiltinMods(root, manifest('h1', FILES), server(FILES).fetchBytes);
  const again = server(FILES);
  assert.equal(await syncBuiltinMods(root, manifest('h1', FILES), again.fetchBytes), 0);
  assert.deepEqual(again.fetched, []);
});

test('mirrors a changed mod: files gone from the repo go away too, the player\'s own mods stay', async () => {
  const root = new Dir();
  await syncBuiltinMods(root, manifest('h1', FILES), server(FILES).fetchBytes);
  const creator = await (await root.getDirectoryHandle('mods')).getDirectoryHandle('Creator', { create: true });
  await (await (await creator.getFileHandle('a.json', { create: true })).createWritable()).close();
  const next = { 'Goliath Prime/monsters/goliath/monster.json': '{"g":2}' };   // Cerebulon left the repo
  await syncBuiltinMods(root, manifest('h2', next), server(next).fetchBytes);
  assert.deepEqual((await root.getDirectoryHandle('mods')).list(), { ...next, 'Creator/a.json': '' });
});

test('the record of what was copied lives outside mods/ (it must not change the mods digest)', async () => {
  const root = new Dir();
  await syncBuiltinMods(root, manifest('h1', FILES), server(FILES).fetchBytes);
  assert.deepEqual([...root.files.keys()], ['builtin_mods.json']);
});

test('the files can be downloaded before the game starts, and the copy then writes them without fetching again', async () => {
  const root = new Dir();
  const { fetched, fetchBytes } = server(FILES);
  const bytes = await downloadBuiltinMods(root, manifest('h1', FILES), fetchBytes);   // on the front panel
  assert.deepEqual([...bytes.keys()].sort(), Object.keys(FILES).sort());
  const later = [];   // at the game's start: what is in memory, else the network
  assert.equal(await syncBuiltinMods(root, manifest('h1', FILES), async (p) => bytes.get(p) ?? (later.push(p), fetchBytes(p))), 2);
  assert.deepEqual(later, []);
  assert.equal(fetched.length, 2);
  assert.deepEqual((await root.getDirectoryHandle('mods')).list(), FILES);
  // the same built-in mods already there: nothing to download
  assert.equal((await downloadBuiltinMods(root, manifest('h1', FILES), fetchBytes)).size, 0);
  assert.equal(fetched.length, 2);
});

// the files the manifest marks afterFirstFrame only change the picture: an online match leaves them for after the fight's first frame,
// then stores them for the next start
const TEX = {
  ...FILES,
  'recompiled_logo/SHELL/shell_t0140.png': 'L0',
  'recompiled_logo/SHELL/SHELL_RTX_T0012.PNG': 'L1',
};

test('an online match copies before the fight every file the manifest does not mark, whatever its name', async () => {
  const root = new Dir();
  const files = { ...TEX, 'Cerebulon/MON/lizard0_t0004.png': 'P' };
  const { fetched, fetchBytes } = server(files);
  assert.equal(await syncBuiltinMods(root, manifest('h1', files), fetchBytes, { defer: true }), 3);
  assert.deepEqual((await root.getDirectoryHandle('mods')).list(), { ...FILES, 'Cerebulon/MON/lizard0_t0004.png': 'P' });
  assert.deepEqual(fetched.sort(), ['Cerebulon/MON/lizard0_t0004.png', ...Object.keys(FILES)].sort());
});

test('an online match downloads and copies no texture before the fight; they are listed as missing', async () => {
  const root = new Dir();
  const { fetched, fetchBytes } = server(TEX);
  const bytes = await downloadBuiltinMods(root, manifest('h1', TEX), fetchBytes, { defer: true });
  assert.deepEqual([...bytes.keys()].sort(), Object.keys(FILES).sort());
  assert.equal(await syncBuiltinMods(root, manifest('h1', TEX), async (p) => bytes.get(p) ?? fetchBytes(p), { defer: true }), 2);
  assert.deepEqual((await root.getDirectoryHandle('mods')).list(), FILES);
  assert.deepEqual(fetched.sort(), Object.keys(FILES).sort());
  const { missingTextures } = createRequire(import.meta.url)('./builtin_mods.js');
  assert.deepEqual((await missingTextures(root, manifest('h1', TEX))).sort(),
    ['recompiled_logo/SHELL/SHELL_RTX_T0012.PNG', 'recompiled_logo/SHELL/shell_t0140.png']);
});

test('a texture missing from mods/ is copied at the next start without deferral, even with the same built-in mods', async () => {
  const root = new Dir();
  await syncBuiltinMods(root, manifest('h1', TEX), server(TEX).fetchBytes, { defer: true });
  const again = server(TEX);
  assert.deepEqual([...(await downloadBuiltinMods(root, manifest('h1', TEX), again.fetchBytes)).keys()].sort(),
    ['recompiled_logo/SHELL/SHELL_RTX_T0012.PNG', 'recompiled_logo/SHELL/shell_t0140.png']);
  assert.equal(await syncBuiltinMods(root, manifest('h1', TEX), again.fetchBytes), 2);
  assert.deepEqual((await root.getDirectoryHandle('mods')).list(), TEX);
  const { missingTextures } = createRequire(import.meta.url)('./builtin_mods.js');
  assert.deepEqual(await missingTextures(root, manifest('h1', TEX)), []);
  assert.equal(await syncBuiltinMods(root, manifest('h1', TEX), again.fetchBytes), 0);
});

test('after the fight\'s first frame only the missing textures are stored; with other built-in mods recorded nothing is touched', async () => {
  const { storeTextures } = createRequire(import.meta.url)('./builtin_mods.js');
  const root = new Dir();
  await syncBuiltinMods(root, manifest('h1', TEX), server(TEX).fetchBytes, { defer: true });
  // the copy at the start did not finish (another hash recorded): the running game's mods stay as they are
  const other = server(TEX);
  assert.equal(await storeTextures(root, manifest('h2', TEX), other.fetchBytes), 0);
  assert.deepEqual(other.fetched, []);
  assert.deepEqual((await root.getDirectoryHandle('mods')).list(), FILES);
  const later = server(TEX);
  assert.equal(await storeTextures(root, manifest('h1', TEX), later.fetchBytes), 2);
  assert.deepEqual(later.fetched.sort(), ['recompiled_logo/SHELL/SHELL_RTX_T0012.PNG', 'recompiled_logo/SHELL/shell_t0140.png']);
  assert.deepEqual((await root.getDirectoryHandle('mods')).list(), TEX);
  assert.equal(await storeTextures(root, manifest('h1', TEX), later.fetchBytes), 0);
});

// a root whose `n`th look at the record once armed waits for `gate` (another tab's work done meanwhile); `plain`: the same folder
// without the gate, the other tab's view
function heldRoot(n, gate) {
  const root = new Dir();
  let looks = null, reached;
  const held = new Promise((r) => { reached = r; });
  const get = root.getFileHandle.bind(root);
  root.getFileHandle = async (name, opts) => {
    if (name === 'builtin_mods.json' && !opts?.create && looks !== null && ++looks === n) { looks = null; reached(); await gate; }
    return get(name, opts);
  };
  const plain = Object.create(root);
  plain.getFileHandle = get;
  return { root, plain, held, arm: () => { looks = 0; } };
}

test('a sync reads the record once: another tab that synced meanwhile never leaves this one with the mods removed', async () => {
  let open;
  const gate = new Promise((r) => { open = r; });
  const { root, plain, held, arm } = heldRoot(2, gate);
  await syncBuiltinMods(root, manifest('h1', FILES), server(FILES).fetchBytes, { locks: null });
  arm();
  const first = syncBuiltinMods(root, manifest('h2', FILES), server(FILES).fetchBytes, { locks: null });
  await Promise.race([held, first]);
  await syncBuiltinMods(plain, manifest('h2', FILES), server(FILES).fetchBytes, { locks: null });   // the other tab, all the way
  open();
  await first;
  assert.deepEqual((await root.getDirectoryHandle('mods')).list(), FILES);
});

test('two syncs at once, under the page\'s lock, run one after the other', async () => {
  const root = new Dir();
  const order = [];
  const slow = (tag) => async (path) => { order.push(`${tag} ${path}`); await new Promise((r) => setTimeout(r, 5)); return new TextEncoder().encode(FILES[path]); };
  await Promise.all([syncBuiltinMods(root, manifest('h1', FILES), slow('a')), syncBuiltinMods(root, manifest('h1', FILES), slow('b'))]);
  assert.deepEqual(order.map((o) => o[0]), ['a', 'a']);   // the second found the same built-in mods there: nothing to copy
  assert.deepEqual((await root.getDirectoryHandle('mods')).list(), FILES);
});

test('a store checks the record again right before it writes: a sync of other built-in mods meanwhile stops it', async () => {
  const root = new Dir();
  await syncBuiltinMods(root, manifest('h1', TEX), server(TEX).fetchBytes, { defer: true });
  const fetchBytes = async (path) => {   // another tab's page copies newer built-in mods while this one downloads
    await syncBuiltinMods(root, manifest('h2', FILES), server(FILES).fetchBytes, { locks: null });
    return new TextEncoder().encode(TEX[path]);
  };
  assert.equal(await storeTextures(root, manifest('h1', TEX), fetchBytes, { locks: null }), 0);
  assert.deepEqual((await root.getDirectoryHandle('mods')).list(), FILES);
});

test('a stored texture is still there at the next online start, which copies and fetches nothing', async () => {
  const root = new Dir();
  await syncBuiltinMods(root, manifest('h1', TEX), server(TEX).fetchBytes, { defer: true });
  await storeTextures(root, manifest('h1', TEX), server(TEX).fetchBytes);
  const next = server(TEX);
  assert.equal((await downloadBuiltinMods(root, manifest('h1', TEX), next.fetchBytes, { defer: true })).size, 0);
  assert.equal(await syncBuiltinMods(root, manifest('h1', TEX), next.fetchBytes, { defer: true }), 0);
  assert.deepEqual(next.fetched, []);
  assert.deepEqual((await root.getDirectoryHandle('mods')).list(), TEX);
});

// navigator.locks for one lock name: callers run one after the other, in order
const oneLock = () => {
  let tail = Promise.resolve();
  return { request: (name, fn) => { const run = tail.then(fn); tail = run.catch(() => {}); return run; } };
};

test('a store holds the page\'s lock only to check and write: another tab\'s start does not wait for the download', async () => {
  const root = new Dir();
  const locks = oneLock();
  await syncBuiltinMods(root, manifest('h1', TEX), server(TEX).fetchBytes, { defer: true, locks });
  const synced = [];
  const fetchBytes = async (path) => {   // another tab starts with the same built-in mods while this one downloads
    const start = syncBuiltinMods(root, manifest('h1', TEX), server(TEX).fetchBytes, { defer: true, locks }).then(() => 'done');
    synced.push(await Promise.race([start, new Promise((r) => setTimeout(() => r('waiting'), 50))]));
    return new TextEncoder().encode(TEX[path]);
  };
  assert.equal(await storeTextures(root, manifest('h1', TEX), fetchBytes, { locks }), 2);
  assert.deepEqual(synced, ['done', 'done']);
  assert.deepEqual((await root.getDirectoryHandle('mods')).list(), TEX);
});
