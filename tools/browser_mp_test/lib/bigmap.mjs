// ABOUTME: Reads a wotm_server log for big-map world events (whether the world left its big-map city because no fighter there could play
// ABOUTME: it, not by its ordinary rotation), the page's big-map refusal, the phone views and their verdict, a waiting page's verdict, the copy's CPU per thread; starts that world locally.
import { cpSync, existsSync, openSync, readFileSync, rmSync } from 'node:fs';
import { join } from 'node:path';
import { spawn, spawnSync } from 'node:child_process';
import { createRequire } from 'node:module';
import { fileURLToPath } from 'node:url';
import { REPO, drawsAsAsked, startLocal } from './infra.mjs';
import { sleep } from './player.mjs';

const esc = (s) => String(s).replace(/[.*+?^${}()|[\]\\]/g, '\\$&');

// true when the log says the world on `from` moved off it for being a big map nobody could play, to `to`. The ordinary end-of-fight
// line ("the fight on stage <from> is over; the world moves to stage <to>") does not count: with two cities it reaches `to` anyway
export function movedOffBigMap(log, from, to) {
  const f = esc(from), t = esc(to);
  const leftAlone = new RegExp(`no fighter left can play the big map on stage ${f}: the world rotates now\\n[^]*the fight on stage ${f} is over; the world moves to stage ${t}\\b`);
  const atAdmission = new RegExp(`stage ${f} is a big map nobody here can play; the world moves to stage ${t}\\b`);
  return leftAlone.test(log) || atAdmission.test(log);
}

// The sentences the page shows refusing a big-map world: a messages.js's own (this checkout's web/messages.js, or the site's under test,
// which can be another build), for the server's two refusals (no 128 MB game; a 30 Hz device the stream can't carry:
// native/net/wotm_world_stages.hpp bigMapRefusal) worded by each reason the page has (web/lobby.js bigMapWording), so the check follows
// any change of wording
const OWN_MESSAGES = fileURLToPath(new URL('../../../web/messages.js', import.meta.url));
export function worldRefusals(messagesPath = OWN_MESSAGES) {
  const { friendlyError } = createRequire(import.meta.url)(messagesPath);
  const tail = '; the world moves to another city when nobody can play it: try again later';
  const server = [`bigmap-ram this world's city, stage 1, is a big map, which only a game with 128 MB of RAM can load (this one has 64)${tail}`,
    `bigmap-ram this world's city, stage 1, is a big map, which a 30 Hz device plays only on the server's stream, which can't carry this one there now${tail}`];
  const had = globalThis.wotmBigMapBlock, out = new Set();
  try {
    for (const block of ['', 'none', 'memory', 'gl', 'phone']) {
      globalThis.wotmBigMapBlock = block;
      for (const text of server) out.add(friendlyError(text));
    }
  } finally {
    if (had === undefined) delete globalThis.wotmBigMapBlock; else globalThis.wotmBigMapBlock = had;
  }
  return [...out];
}

// the page's line refusing it a big-map world (one of `refusals`, worldRefusals), or null
export function bigMapRefusal(pageText, refusals = worldRefusals()) {
  return pageText.split('\n').find((line) => refusals.some((r) => line.includes(r))) ?? null;
}

// The phone release check's views (bigmap_phones.mjs): an iPhone in WebKit, an Android phone in Playwright's Chromium on the graphics card
// (chromium-gpu: software drawing is refused big maps for its own reason, and the installed Chrome can take Lane's focus), and each phone's
// screen without phone signals
export const PHONE_VIEWS = [
  { name: 'iphone', args: ['--browser', 'webkit', '--phone'], expect: 'refused', reason: 'phone', what: 'iPhone 13 sideways, WebKit' },
  { name: 'android', args: ['--browser', 'chromium-gpu', '--phone'], expect: 'refused', reason: 'phone', what: 'Android phone, Chromium mobile emulation on the GPU' },
  { name: 'iphone-size', args: ['--browser', 'webkit', '--phone-size'], expect: 'joined', what: "an iPhone's screen, no phone signals, WebKit" },
  { name: 'android-size', args: ['--browser', 'chromium-gpu', '--phone-size'], expect: 'joined', what: "an Android phone's screen, no phone signals, Chromium on the GPU" },
  { name: 'iphone-flag', args: ['--browser', 'webkit', '--phone', '--bigmap-phone'], expect: 'joined', what: 'iPhone 13 sideways, WebKit, WOTM_BIGMAP_PHONE=1' },
  { name: 'android-flag', args: ['--browser', 'chromium-gpu', '--phone', '--bigmap-phone'], expect: 'joined', what: 'Android phone, Chromium mobile emulation on the GPU, WOTM_BIGMAP_PHONE=1' },
];

// A bigmap_join.mjs result against what the view expects: 'refused' (the page's gate keeps it off the big map) or 'joined' (it draws the
// copy's stream). {ok, why}: a join needs a first frame, a thin frame rate, no unexpected console error, and it stays on the stream (no
// promotion or game frame rate, no desync, not taken out)
export function judgeJoin(expect, r, reason = '') {
  const errors = r.consoleErrors?.count ? `; ${r.consoleErrors.count} console error(s), first: ${r.consoleErrors.first[0]}` : '';
  // a chromium-gpu view must draw on the graphics card (r.renderer, the page's WebGL renderer): otherwise its verdict says nothing
  // (a run that failed before the renderer was read, r.renderer undefined, says why instead)
  if (r.renderer === undefined && r.error) return { ok: false, why: `${r.error}${errors}` };
  if (!drawsAsAsked(r.browser, r.renderer)) return { ok: false, why: `chromium-gpu drew in software (${r.renderer || 'no renderer named'})` };
  // `reason`: the page's own reason the view must be refused for (window.wotmBigMapBlock: 'phone', 'gl', 'memory'), so a phone view
  // refused for drawing in software does not pass as refused for being a phone
  if (r.refused && reason && r.refusedBy !== reason)
    return { ok: false, why: `refused for ${r.refusedBy || 'an unknown reason'}, not ${reason}: ${r.refused}${errors}` };
  if (r.refused) return { ok: expect === 'refused' && !errors, why: `refused${reason ? ` (${reason})` : ''}: ${r.refused}${errors}` };
  if (r.error) return { ok: false, why: `${r.error}${errors}` };
  if (expect === 'refused') return { ok: false, why: `joined (first frame ${r.firstFrameS} s) where it must be refused` };
  if (!r.seatFps?.thin) return { ok: false, why: `first frame ${r.firstFrameS} s, but no thin frame rate (it never drew the stream)${errors}` };
  const drew = `first frame ${r.firstFrameS} s, thin ${r.seatFps.thin} fps (min ${r.seatFps.thinMin})`;
  // a phone on a big map stays on the stream: its own game there is what the check exists to catch
  const ev = r.events ?? {};
  if (ev.promoted > 0 || r.seatFps.game > 0)
    return { ok: false, why: `${drew}, but it left the stream for its own game (promoted ${ev.promoted ?? 0}, game ${r.seatFps.game ?? 0} fps)${errors}` };
  if (ev.desync > 0) return { ok: false, why: `${drew}, but the server saw ${ev.desync} desync(s)${errors}` };
  if (ev.takenOut > 0) return { ok: false, why: `${drew}, but the server took it out${errors}` };
  return { ok: !errors, why: `${drew}${errors}` };
}

// the monsters of a past-16 fight with `seats` seats that asks for `asked` (wotm_net_server.hpp Server::bigMapFightMonsters): the
// setting, at most 26 AIs past the game's players (min(seats, 4)), and never fewer than the seats
export function past16FightMonsters(seats, asked) {
  return Math.max(seats, Math.min(asked, Math.min(seats, 4) + 26));
}

// Each thread's CPU over a window, in ms per frame of `frames`, busiest first, from two lists of its threads' CPU times in seconds as
// ps -M gives them (by position: no thread ids). null when the threads changed in the window: a different count, or a time that went
// down (one thread ended and another started), since then positions no longer name the same threads
export function threadMsPerFrame(before, after, frames) {
  if (!after.length || before.length !== after.length || after.some((t, i) => t < before[i])) return null;
  return after.map((t, i) => Math.round(((t - before[i]) * 1000 / frames) * 100) / 100).sort((a, b) => b - a);
}

// bigmap_world.mjs --fill: how `fill` thin load bots seat a world of `seats` places (the fight's `bigSeats` past 16, 0: none) and leave
// places for the pages (C1, F1) and, with `native`, N1. Up to the world's places start the fight; the rest drop into it. Past 16 bots
// the world has its 16 places (`seatsGiven`: --seats was asked for, so another count is refused). `past16`: the pages' seats are past
// 16 (every place below is a bot's). { error } when it cannot seat them all
export function fillPlan({ fill, seats, seatsGiven, bigSeats, native }) {
  if (fill === 0) return { seats, first: 0, dropIns: 0, past16: false };
  if (!Number.isInteger(fill) || fill < 1) return { error: '--fill takes a whole number of bots, 1 or more' };
  let s = seats;
  if (fill > 16) {
    if (!bigSeats) return { error: '--fill past 16 needs --big-seats (the fight\'s seats past 16)' };
    if (seatsGiven && seats !== 16) return { error: '--fill past 16 needs the world\'s 16 places (--seats 16)' };
    s = 16;
  }
  const need = native ? 3 : 2;   // N1, C1 and F1 hold places too
  const places = bigSeats || s;
  if (fill > places - need) return { error: `--fill ${fill} leaves no place for ${native ? 'N1, C1 and F1' : 'C1 and F1'}: at most ${places - need}` };
  const first = Math.min(fill, s);
  return { seats: s, first, dropIns: fill - first, past16: bigSeats > 0 && fill >= 16 };
}

// The waiting page's variables (bigmap_wait.mjs): muted, and PS2X_STATS so its game prints the frame lines waitTimeline counts
// (native/runtime/wotm_present.inc prints them only with it)
export const WAIT_PAGE_ENV = { WOTM_MUTE: '1', PS2X_STATS: '1' };

// the game's frame line ("<s>s [native] frame <n> redraws=", one every 300 frames) and the first line the page logs as its game starts
const FRAME_LINE = /^[\d.]+s \[native\] frame \d+ redraws=/;
const BOOT_LINE = /^[\d.]+s \[boot\]\s+[\d.]+ s\s+starting the runtime/;

// A bigmap_wait.mjs run's timeline, from what the harness saw with the time it saw it (ms): `serverLines`, the server's log lines ({t, l},
// in order; those seen after `frozenAt`, when the harness took the log for its verdict, do not count), `lines`, the lobby lines the page
// got ({t, l}), and `pageLines`, the page's log lines ({t, l}, across reloads). The big fight is the last stage 1 match with N1 before
// P1's wait line ("P1 can't play the fight on the big map of stage 1"); it ends at the first "match over" or "the fight on stage 1 is
// over" of the same lobby after that line. wait: whether the server put P1 on the waiting list, a WORLD line said wait=bigmap, the big
// fight ended, P1 got a seat or a match in it, the page's first MATCH came before the end was seen, and how many game boots and game frame
// lines the page logged before its first MATCH. next (only once the big fight ended): that first MATCH whatever its stage, and the game
// frame lines after it and before the next MATCH, the first one in seconds after `clickAt`
export function waitTimeline({ serverLines, lines, pageLines, clickAt, frozenAt = Infinity }) {
  const log = serverLines.filter((x) => x.t <= frozenAt);
  const waitAt = log.findIndex((x) => /P1 can't play the fight on the big map of stage 1: waits for the next fight/.test(x.l));
  const lobby = waitAt < 0 ? null : /lobby (\S+): /.exec(log[waitAt].l)?.[1] ?? null;
  const inLobby = (x) => lobby !== null && x.l.includes(`lobby ${lobby}: `);
  const big = waitAt < 0 ? -1 : log.findLastIndex((x, i) => i < waitAt && inLobby(x) && /match with \d+ player\(s\) \([^)]*\bN1\b[^)]*\), stage 1,/.test(x.l));
  const endAt = big < 0 ? -1 : log.findIndex((x, i) => i > waitAt && inLobby(x) && /: (match over; lobby waiting again|the fight on stage 1 is over)/.test(x.l));
  const during = big < 0 ? [] : log.slice(big + 1, endAt < 0 ? log.length : endAt);
  const matches = lines.filter((x) => /^MATCH /.test(x.l));
  const firstMatch = matches[0] ?? null;
  const beforeMatch = (x) => !firstMatch || x.t < firstMatch.t;
  const wait = {
    logged: waitAt >= 0,
    worldWait: lines.some((x) => /^WORLD /.test(x.l) && /\bwait=bigmap\b/.test(x.l)),
    ended: endAt >= 0,
    seatedInBigFight: during.some((x) => /P1 joins the fight in seat/.test(x.l)),
    matchedInBigFight: during.some((x) => /match with \d+ player\(s\) \([^)]*\bP1\b[^)]*\)/.test(x.l)),
    matchBeforeEnd: firstMatch !== null && (endAt < 0 || firstMatch.t <= log[endAt].t),
    bootsBeforeMatch: pageLines.filter((x) => BOOT_LINE.test(x.l) && beforeMatch(x)).length,
    framesBeforeMatch: pageLines.filter((x) => FRAME_LINE.test(x.l) && beforeMatch(x)).length,
  };
  if (!wait.ended || !firstMatch) return { wait, next: { match: null, stage: null, bigmap: false, frames: 0, firstFrameS: null } };
  const nextMatchAt = matches[1]?.t ?? Infinity;
  const frames = pageLines.filter((x) => FRAME_LINE.test(x.l) && x.t > firstMatch.t && x.t < nextMatchAt);
  return {
    wait,
    next: {
      match: firstMatch.l,
      stage: /\bstage=(\S+)/.exec(firstMatch.l)?.[1] ?? null,
      bigmap: /\bbigmap=1\b/.test(firstMatch.l),
      frames: frames.length,
      firstFrameS: frames.length ? Number(((frames[0].t - clickAt) / 1000).toFixed(1)) : null,
    },
  };
}

// A bigmap_wait.mjs result against the stage its next fight must play. {ok, why}: P1 (a 64 MB page) came into the big-map fight, the
// server put it on the waiting list (its log, and a WORLD line with wait=bigmap), the page showed the waiting card with no refusal, and
// until that fight ended P1 got no seat and no match, and before its first MATCH (after that end) the page booted no game and drew no
// frame (waitTimeline); that first MATCH is on `stage` with no bigmap=1, and its game drew frames in that fight (on CENTRAL the copy logs the stock stage). A take-out after those first frames
// passes and is reported: a software-drawn browser can't keep a fight's pace
export function judgeWait(r, { stage }) {
  const errors = r.consoleErrors?.count ? `; ${r.consoleErrors.count} console error(s), first: ${r.consoleErrors.first[0]}` : '';
  const fail = (why) => ({ ok: false, why: `${why}${errors}` });
  if (r.error) return fail(r.error);
  const w = r.wait ?? {}, n = r.next ?? {};
  if (w.refusal) return fail(`the page was refused: ${w.refusal}`);
  if (!w.logged) return fail('the server never put P1 on the waiting list for the big-map fight');
  if (!w.worldWait) return fail('no WORLD line said wait=bigmap to the page');
  if (!w.card) return fail('the page showed no waiting card');
  if (!w.ended) return fail('the big-map fight never ended in the server log');
  if (w.seatedInBigFight) return fail('P1 took a seat in the big-map fight');
  if (w.matchedInBigFight) return fail('P1 got a MATCH before the big-map fight ended');
  if (w.matchBeforeEnd) return fail("P1's first MATCH came before the big-map fight ended");
  if (w.bootsBeforeMatch > 0) return fail(`the page booted its game during the wait (${w.bootsBeforeMatch} time(s) before its first MATCH)`);
  if (w.framesBeforeMatch > 0) return fail(`the page drew ${w.framesBeforeMatch} game frame line(s) before its first MATCH`);
  if (!n.stage) return fail('P1 played no next fight');
  if (n.stage !== stage) return fail(`P1's first MATCH after the wait is on stage ${n.stage}, not stage ${stage}`);
  if (n.bigmap) return fail("P1's MATCH for the next fight says bigmap=1");
  if (stage === '1' && !n.copyStock) return fail("the copy did not log CENTRAL's stock stage for the next fight");
  if (n.firstFrameS == null) return fail('the page drew no frame of its game in the next fight');
  const out = r.takenOut > 0 ? `; taken out ${r.takenOut} time(s) after its first frames (the browser's pace)` : '';
  return { ok: !errors, why: `waited on the card, then played stage ${n.stage} (first frame ${n.firstFrameS} s)${out}${errors}` };
}

// The local big-map world bigmap_join.mjs and bigmap_wait.mjs run, in `out`: wotm_server --world with bots, the server clock and the thin
// stream, CENTRAL (stage 1) its big-map city (--bigmap-stages 1) and `worldArgs` its cities and rotation, its copy the 128 MB native
// build (runtime/build_server) with REPO/mods and `mods` (one of whose mods must make CENTRAL a big map), serving a copy of `site` (a
// web_dist built with tools/build_web.sh --big; default <runtime>/web_dist) with those mods. startNative() starts N1, a native 128 MB
// thin player (hidden, muted) that starts the big-map fight (false when it got no fight); stopNative() ends it, stop() everything.
// Throws an Error with exitCode 2 when a part is missing
export async function startBigMapWorld({ mods: modsIn, site: siteIn = '', server = '', out, worldArgs = ['--world-stages', '1,4'] }) {
  const missing = (message) => Object.assign(new Error(message), { exitCode: 2 });
  if (!existsSync(modsIn)) throw missing(`no mods folder at ${modsIn}`);
  const rt = join(REPO, 'runtime');
  const site0 = siteIn || join(rt, 'web_dist');
  if (!existsSync(join(site0, 'big', 'wotm.wasm'))) throw missing(`no big/wotm.wasm in ${site0}: sh tools/build_web.sh --big`);
  if (!existsSync(join(site0, 'messages.js'))) throw missing(`no messages.js in ${site0}: not a web_dist (tools/build_web.sh)`);
  // the big-map refusal as the site under test words it (its own messages.js: the site can be another build than this checkout)
  const siteRefusals = worldRefusals(join(site0, 'messages.js'));
  const exe = join(rt, 'build_server', 'ps2xRuntime', 'wotm');
  if (!existsSync(exe)) throw missing(`no ${exe}: sh tools/setup_server_build.sh`);
  const mods = join(out, 'mods');
  rmSync(mods, { recursive: true, force: true });
  cpSync(join(REPO, 'mods'), mods, { recursive: true });
  cpSync(modsIn, mods, { recursive: true });
  const big = spawnSync('python3', [join(REPO, 'tools/bigmap_stages.py'), mods], { encoding: 'utf8' }).stdout.trim();
  if (!`,${big},`.includes(',1,')) throw missing(`no mod in ${modsIn} makes CENTRAL a big map`);
  const site = join(out, 'site');
  rmSync(site, { recursive: true, force: true });
  cpSync(site0, site, { recursive: true });
  const wm = spawnSync('python3', [join(REPO, 'tools/web_mods.py'), mods, join(site, 'mods')], { encoding: 'utf8' });
  if (wm.status) throw Object.assign(new Error(`web_mods.py failed: ${wm.stderr}`), { exitCode: 1 });

  const iso = readFileSync(join(rt, '.wotm_iso'), 'utf8').trim();
  const local = await startLocal({
    site, data: join(rt, 'web_data'), server: server || join(REPO, 'native/net/build/wotm_server'), outDir: out,
    serverArgs: ['--world', '--world-bots', '--world-wait', '15', ...worldArgs, '--bigmap-stages', '1', '--server-clock',
      '--thin-stream', '--sim-exe', exe, '--sim-elf', join(rt, 'discroot/SCUS_971.97'), '--sim-iso', iso, '--sim-log', out,
      '--sim-env', `WOTM_MODS=${mods}`],
  });
  const caffeinate = spawn('caffeinate', ['-d', '-i', '-s', '-w', String(process.pid)], { stdio: 'ignore' });   // never -u

  const n1 = { env: join(out, 'n1.env'), log: join(out, 'n1.err.log'), procs: [] };
  async function startNative() {
    const build = readFileSync(join(rt, 'build_server/ps2xRuntime/wotm.buildid'), 'utf8').trim();
    n1.procs.push(spawn('python3', [join(REPO, 'tools/net_lobby.py'), '--server', `127.0.0.1:${local.tcpPort}`, '--build', build, '--code', 'WRLD',
      '--name', 'N1', '--monster', '3', '--thin', '--ram', '128', '--stay'], { stdio: ['ignore', openSync(n1.env, 'w'), openSync(join(out, 'n1.lobby.log'), 'w')] }));
    const end = Date.now() + 120000;
    while (Date.now() < end && !/^WOTM_NET=/m.test(existsSync(n1.env) ? readFileSync(n1.env, 'utf8') : '')) await sleep(1000);
    const env = { ...process.env, PS2X_CD_IMAGE: iso, PS2X_NO_VU1: '1', PS2X_NO_VIF1: '1', PS2X_NO_GS: '1', PS2X_SCENE: '1', PS2X_FMV: '1',
      WOTM_MUTE: '1', WOTM_BACKGROUND: '2', WOTM_SETTINGS: '0', WOTM_MODS: mods };
    for (const line of readFileSync(n1.env, 'utf8').split('\n')) {
      const i = line.indexOf('=');
      if (i > 0) env[line.slice(0, i)] = line.slice(i + 1);
    }
    if (!env.WOTM_NET) return false;
    n1.procs.push(spawn(exe, [join(rt, 'discroot/SCUS_971.97')], { cwd: join(rt, 'discroot'), env, stdio: ['ignore', 'ignore', openSync(n1.log, 'w')] }));
    return true;
  }
  const stopNative = () => { for (const p of n1.procs) p.kill('SIGTERM'); };
  const stop = async () => {
    stopNative();
    caffeinate.kill('SIGTERM');
    await local.stop();
  };
  return { local, siteRefusals, n1, startNative, stopNative, stop };
}
