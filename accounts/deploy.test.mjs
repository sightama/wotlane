// ABOUTME: Tests for the accounts deploy scripts: the nightly backup (old archives go after 13 days even when tar warns about files the
// ABOUTME: live service changed, a failed tar leaves no archive and fails the unit) and install_vm.sh's refusal of a malformed client id.
import { test } from 'node:test';
import assert from 'node:assert/strict';
import { spawnSync } from 'node:child_process';
import { chmodSync, mkdirSync, mkdtempSync, readdirSync, rmSync, symlinkSync, utimesSync, writeFileSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { join } from 'node:path';

const BACKUP = new URL('./deploy/backup.sh', import.meta.url).pathname;
const INSTALL = new URL('./deploy/install_vm.sh', import.meta.url).pathname;
const DAY_S = 86400;

function folders(t) {
  const dir = mkdtempSync(join(tmpdir(), 'wl-accounts-backup-'));
  t.after(() => rmSync(dir, { recursive: true, force: true }));
  const data = join(dir, 'data'), dest = join(dir, 'backups'), bin = join(dir, 'bin');
  for (const d of [data, dest, bin]) mkdirSync(d);
  writeFileSync(join(data, 'account.json'), '{}');
  fakeDf(bin, 50 * 1024 * 1024);   // plenty free, whatever the machine running the tests has
  return { data, dest, bin };
}

// a tar that writes the archive it is asked for and exits with `rc` (GNU tar's 1: some files changed while it read them)
function fakeTar(bin, rc) {
  writeFileSync(join(bin, 'tar'), `#!/bin/sh\nwhile [ $# -gt 0 ]; do [ "$1" = -czf ] && { echo archive >"$2"; }; shift; done\nexit ${rc}\n`);
  chmodSync(join(bin, 'tar'), 0o755);
}

function aged(dest, name, days) {
  const f = join(dest, name);
  writeFileSync(f, 'old');
  const when = Date.now() / 1000 - days * DAY_S;
  utimesSync(f, when, when);
}

const backup = (data, dest, bin) => spawnSync('sh', [BACKUP, data, dest], { encoding: 'utf8', env: { PATH: bin ? `${bin}:${process.env.PATH}` : process.env.PATH } });

test('the backup keeps archives up to 13 days old and drops older ones, also when tar says files changed as it read them', (t) => {
  const { data, dest, bin } = folders(t);
  fakeTar(bin, 1);
  aged(dest, 'accounts-old14.tar.gz', 14 - 60 / DAY_S);   // a day-14 archive made a minute later in the day than today's run
  aged(dest, 'accounts-old13.tar.gz', 13.01);
  aged(dest, 'accounts-new12.tar.gz', 12.9);
  const r = backup(data, dest, bin);
  assert.equal(r.status, 0, r.stderr);
  const left = readdirSync(dest).sort();
  assert.deepEqual(left.filter((n) => n.includes('old')), []);
  assert.ok(left.includes('accounts-new12.tar.gz'));
  assert.equal(left.filter((n) => /^accounts-\d{8}\.tar\.gz$/.test(n)).length, 1, left.join(' '));
});

test('a tar that fails leaves no archive, still drops old ones, and fails the unit', (t) => {
  const { data, dest, bin } = folders(t);
  fakeTar(bin, 2);
  aged(dest, 'accounts-old.tar.gz', 20);
  const r = backup(data, dest, bin);
  assert.notEqual(r.status, 0);
  assert.deepEqual(readdirSync(dest), []);
});

test('the backup with the real tar archives the data folder', { skip: !/GNU tar/.test(spawnSync('tar', ['--version'], { encoding: 'utf8' }).stdout ?? '') && 'needs GNU tar' }, (t) => {
  const { data, dest, bin } = folders(t);
  writeFileSync(join(data, 'saves.json.abc.tmp'), 'half written');
  const r = backup(data, dest, bin);   // bin holds only the fake df: the real tar runs
  assert.equal(r.status, 0, r.stderr);
  const [archive] = readdirSync(dest);
  const list = spawnSync('tar', ['-tzf', join(dest, archive)], { encoding: 'utf8' }).stdout;
  assert.match(list, /account\.json/);
  assert.doesNotMatch(list, /\.tmp/);
});

// an archive of `kib` KiB, `days` old
function sized(dest, name, days, kib) {
  const f = join(dest, name);
  writeFileSync(f, Buffer.alloc(kib * 1024));
  const when = Date.now() / 1000 - days * DAY_S;
  utimesSync(f, when, when);
}

// a df that reports `freeKib` KiB available (POSIX -P output)
function fakeDf(bin, freeKib) {
  writeFileSync(join(bin, 'df'), `#!/bin/sh\necho 'Filesystem 1024-blocks Used Available Capacity Mounted on'\necho "/dev/x 20000000 1 ${freeKib} 1% /"\n`);
  chmodSync(join(bin, 'df'), 0o755);
}

const backupCapped = (data, dest, bin, maxMib) =>
  spawnSync('sh', [BACKUP, data, dest, String(maxMib)], { encoding: 'utf8', env: { PATH: `${bin}:${process.env.PATH}` } });

test('the archives together stay under the cap: the oldest go first and the newest always stays', (t) => {
  const { data, dest, bin } = folders(t);
  fakeTar(bin, 0);
  fakeDf(bin, 50 * 1024 * 1024);
  sized(dest, 'accounts-a.tar.gz', 5, 1024);
  sized(dest, 'accounts-b.tar.gz', 4, 1024);
  sized(dest, 'accounts-c.tar.gz', 3, 1024);
  const r = backupCapped(data, dest, bin, 2);   // 2 MiB: room for c and tonight's small archive only
  assert.equal(r.status, 0, r.stderr);
  const left = readdirSync(dest).sort();
  assert.deepEqual(left.filter((n) => /accounts-[abc]\./.test(n)), ['accounts-c.tar.gz']);
  assert.equal(left.filter((n) => /^accounts-\d{8}\.tar\.gz$/.test(n)).length, 1, left.join(' '));
});

test('an archive bigger than the cap by itself is kept when it is the newest; every older one goes', (t) => {
  const { data, dest, bin } = folders(t);
  fakeTar(bin, 0);
  fakeDf(bin, 50 * 1024 * 1024);
  sized(dest, 'accounts-a.tar.gz', 2, 1024);
  writeFileSync(join(bin, 'tar'), `#!/bin/sh\nwhile [ $# -gt 0 ]; do [ "$1" = -czf ] && head -c 3145728 /dev/zero >"$2"; shift; done\n`);
  chmodSync(join(bin, 'tar'), 0o755);
  const r = backupCapped(data, dest, bin, 2);
  assert.equal(r.status, 0, r.stderr);
  const left = readdirSync(dest);
  assert.equal(left.length, 1, left.join(' '));
  assert.match(left[0], /^accounts-\d{8}\.tar\.gz$/);
});

test('with too little free space the backup skips tonight, says so and fails the unit, leaving the archives it has', (t) => {
  const { data, dest, bin } = folders(t);
  fakeTar(bin, 0);
  fakeDf(bin, 1024 * 1024);   // 1 GiB free: under the 2 GiB that must stay free
  sized(dest, 'accounts-a.tar.gz', 2, 1);
  sized(dest, 'accounts-expired.tar.gz', 20, 1);
  const r = backupCapped(data, dest, bin, 3072);
  assert.notEqual(r.status, 0);
  assert.match(r.stderr, /free/);
  assert.deepEqual(readdirSync(dest), ['accounts-a.tar.gz']);   // the 13-day rule holds on a skipped night too
});

test('the data folder as a symlink (systemd DynamicUser) counts its target: a night that would leave under 2 GiB free is skipped', (t) => {
  const { data, dest, bin } = folders(t);
  fakeTar(bin, 0);
  const target = join(dest, '..', 'private-data');
  mkdirSync(target);
  writeFileSync(join(target, 'saves.bin'), Buffer.alloc(1024 * 1024));
  rmSync(data, { recursive: true });
  symlinkSync(target, data);
  fakeDf(bin, 2 * 1024 * 1024 + 512);   // 2 GiB + 512 KiB free, 1 MiB of data
  const r = backupCapped(data, dest, bin, 3072);
  assert.notEqual(r.status, 0);
  assert.match(r.stderr, /free/);
  assert.deepEqual(readdirSync(dest), []);
});

test('the 13-day rule holds when df gives nothing readable, and the unit fails saying so', (t) => {
  const { data, dest, bin } = folders(t);
  fakeTar(bin, 0);
  writeFileSync(join(bin, 'df'), '#!/bin/sh\nexit 1\n');
  chmodSync(join(bin, 'df'), 0o755);
  sized(dest, 'accounts-expired.tar.gz', 20, 1);
  const r = backupCapped(data, dest, bin, 3072);
  assert.notEqual(r.status, 0);
  assert.match(r.stderr, /free space/);
  assert.deepEqual(readdirSync(dest), []);
});

test('a cap that is not a number is refused before anything is touched', (t) => {
  const { data, dest, bin } = folders(t);
  fakeTar(bin, 0);
  sized(dest, 'accounts-expired.tar.gz', 20, 1);
  const r = backupCapped(data, dest, bin, '3G');
  assert.equal(r.status, 2);
  assert.match(r.stderr, /usage/i);
  assert.deepEqual(readdirSync(dest), ['accounts-expired.tar.gz']);
});

test("tonight's archive stays even when an older one has a newer time (a clock step, a restored file)", (t) => {
  const { data, dest, bin } = folders(t);
  writeFileSync(join(bin, 'tar'), `#!/bin/sh\nwhile [ $# -gt 0 ]; do [ "$1" = -czf ] && head -c 2097152 /dev/zero >"$2"; shift; done\n`);
  chmodSync(join(bin, 'tar'), 0o755);
  sized(dest, 'accounts-20000101.tar.gz', -1, 2048);   // made "tomorrow"
  const r = backupCapped(data, dest, bin, 3);
  assert.equal(r.status, 0, r.stderr);
  const left = readdirSync(dest);
  assert.equal(left.length, 1, left.join(' '));
  assert.notEqual(left[0], 'accounts-20000101.tar.gz');
});

test('backup.sh without its two folders prints its usage and exits 2', () => {
  const r = spawnSync('sh', [BACKUP], { encoding: 'utf8' });
  assert.equal(r.status, 2);
  assert.match(r.stderr, /usage/i);
});

test('install_vm.sh refuses a client id that is not one plain Google client id, before touching anything', () => {
  for (const id of ['', 'x.apps.googleusercontent.com.evil', 'a b.apps.googleusercontent.com', 'a\nEVIL=1\nb.apps.googleusercontent.com',
    '.apps.googleusercontent.com', 'a;rm.apps.googleusercontent.com']) {
    const r = spawnSync('sh', [INSTALL, id], { encoding: 'utf8' });
    assert.equal(r.status, 2, JSON.stringify(id));
    assert.match(r.stderr, /client id/);
  }
});
