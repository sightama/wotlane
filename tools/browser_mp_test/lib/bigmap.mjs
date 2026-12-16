// ABOUTME: Reads a wotm_server log for big-map world events: whether the world left its big-map city because no fighter there could play
// ABOUTME: it (a fight left with no 128 MB fighter, or a waiting world a 64 MB client asked to join), not by its ordinary rotation.

const esc = (s) => String(s).replace(/[.*+?^${}()|[\]\\]/g, '\\$&');

// true when the log says the world on `from` moved off it for being a big map nobody could play, to `to`. The ordinary end-of-fight
// line ("the fight on stage <from> is over; the world moves to stage <to>") does not count: with two cities it reaches `to` anyway
export function movedOffBigMap(log, from, to) {
  const f = esc(from), t = esc(to);
  const leftAlone = new RegExp(`no fighter left can play the big map on stage ${f}: the world rotates now\\n[^]*the fight on stage ${f} is over; the world moves to stage ${t}\\b`);
  const atAdmission = new RegExp(`stage ${f} is a big map nobody here can play; the world moves to stage ${t}\\b`);
  return leftAlone.test(log) || atAdmission.test(log);
}
