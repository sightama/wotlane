// ABOUTME: Reads a wotm_server log for big-map world events (whether the world left its big-map city because no fighter there could play
// ABOUTME: it, not by its ordinary rotation), the page's big-map refusal, the phone views and their verdict, and the copy's CPU per thread.
import { createRequire } from 'node:module';
import { fileURLToPath } from 'node:url';
import { drawsAsAsked } from './infra.mjs';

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
