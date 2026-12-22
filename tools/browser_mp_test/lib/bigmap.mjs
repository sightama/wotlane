// ABOUTME: Reads a wotm_server log for big-map world events (whether the world left its big-map city because no fighter there could play
// ABOUTME: it, not by its ordinary rotation) and works out the copy's CPU per thread over a measured window.

const esc = (s) => String(s).replace(/[.*+?^${}()|[\]\\]/g, '\\$&');

// true when the log says the world on `from` moved off it for being a big map nobody could play, to `to`. The ordinary end-of-fight
// line ("the fight on stage <from> is over; the world moves to stage <to>") does not count: with two cities it reaches `to` anyway
export function movedOffBigMap(log, from, to) {
  const f = esc(from), t = esc(to);
  const leftAlone = new RegExp(`no fighter left can play the big map on stage ${f}: the world rotates now\\n[^]*the fight on stage ${f} is over; the world moves to stage ${t}\\b`);
  const atAdmission = new RegExp(`stage ${f} is a big map nobody here can play; the world moves to stage ${t}\\b`);
  return leftAlone.test(log) || atAdmission.test(log);
}

// the page's sentence refusing it a big-map world (web/messages.js bigmap-ram: no 128 MB game, or software rendering), or null
export function bigMapRefusal(pageText) {
  return /[^\n]*(big map that this game can't load|big map, and this browser draws without the graphics card)[^\n]*/.exec(pageText)?.[0] ?? null;
}

// A bigmap_join.mjs result against what the view expects: 'refused' (the page's gate keeps it off the big map) or 'joined' (it draws the
// copy's stream). {ok, why}: a join needs a first frame, a thin frame rate, no unexpected console error, and it stays on the stream (no
// promotion or game frame rate, no desync, not taken out)
export function judgeJoin(expect, r) {
  const errors = r.consoleErrors?.count ? `; ${r.consoleErrors.count} console error(s), first: ${r.consoleErrors.first[0]}` : '';
  if (r.refused) return { ok: expect === 'refused' && !errors, why: `refused: ${r.refused}${errors}` };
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

// Each thread's CPU over a window, in ms per frame of `frames`, busiest first, from two lists of its threads' CPU times in seconds as
// ps -M gives them (by position: no thread ids). null when the threads changed in the window: a different count, or a time that went
// down (one thread ended and another started), since then positions no longer name the same threads
export function threadMsPerFrame(before, after, frames) {
  if (!after.length || before.length !== after.length || after.some((t, i) => t < before[i])) return null;
  return after.map((t, i) => Math.round(((t - before[i]) * 1000 / frames) * 100) / 100).sort((a, b) => b - a);
}
