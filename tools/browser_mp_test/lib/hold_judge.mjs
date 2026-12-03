// ABOUTME: The verdict of a slow_note.mjs case: given which member is slow (or nobody) and the notes the two pages showed over the match,
// ABOUTME: lists what is wrong. Every note shown must name the right member with the right cause, not just the first one.

const shown = (events) => events.filter((e) => e.note);

// `expect`: { slow: index of the slow player or null, cause: 'device' | 'connection', mustHide: the other page's note must go again after
// it showed }; `seen`: per page, the events { s, note } (note null: hidden). Returns the problems, [] when the case passes
export function judge(expect, seen) {
  const bad = [];
  if (expect.slow === null) {
    seen.forEach((events, i) => { if (shown(events).length) bad.push(`P${i + 1} showed a note in a fair match: "${shown(events)[0].note.head}"`); });
    return bad;
  }
  const observer = expect.slow === 0 ? 1 : 0;
  const check = (page, headOf, wantYou) => {
    const notes = shown(seen[page]);
    if (!notes.length) return bad.push(`P${page + 1} never showed a note`);
    for (const { s, note } of notes) {
      if (note.head !== headOf || !note.detail.includes(expect.cause) || Boolean(note.you) !== wantYou)
        bad.push(`P${page + 1} at ${s} s showed "${note.head}: ${note.detail}"`);
    }
  };
  check(observer, `P${expect.slow + 1} holds the match back`, false);
  check(expect.slow, 'You hold the match back', true);
  if (expect.mustHide) {
    for (const page of [observer, expect.slow]) {
      const events = seen[page];
      const first = events.findIndex((e) => e.note);
      if (first < 0 || !events.slice(first).some((e) => !e.note)) bad.push(`P${page + 1}'s note never went again`);
    }
  }
  return bad;
}
