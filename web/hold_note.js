// ABOUTME: The note that says who holds an online match back and whether it looks like their connection or their device: reads the
// ABOUTME: server's HOLD line and writes text on the page. Presentation only: it touches no game state and sends nothing.

// HOLD <code> <slot|-> [connection|device] (wire level 3): the match's slot that the others keep waiting on, and what it looks like
// (a long or unsteady round trip, or a device whose game runs behind); "-" when nobody holds the match back now
export function parseHold(parsed) {
  const [code = '', slot = '-', cause = ''] = parsed.words;
  const n = /^\d+$/.test(slot) ? Number(slot) : null;
  if (n === null || (cause !== 'connection' && cause !== 'device')) return { code, slot: null, cause: null };
  return { code, slot: n, cause };
}

const DETAIL = {
  device: { you: 'looks like your device (low game fps)', other: 'looks like their device (low game fps)' },
  connection: { you: 'looks like your connection (late inputs, high ping)', other: 'looks like their connection (late inputs, high ping)' },
};

// The two lines the note shows for a HOLD (`hold`: parseHold's slot and cause), or null when there is nothing to show; `names` are the
// match's names in slot order and `you` is this player's slot
export function holdNote(hold, names, you) {
  if (hold?.slot == null || !DETAIL[hold.cause] || !names[hold.slot]) return null;
  const you_ = hold.slot === you;
  return {
    headline: you_ ? 'You hold the match back' : `${names[hold.slot]} holds the match back`,
    detail: DETAIL[hold.cause][you_ ? 'you' : 'other'],
    you: you_,
  };
}

// The page's note (index.html #hold, #holdHead, #holdDetail): show(hold) fills it from a HOLD and hides it when nobody holds the match
// back or the line says nothing the page can name
export function mountHold({ doc, names, you }) {
  const root = doc.getElementById('hold'), head = doc.getElementById('holdHead'), detail = doc.getElementById('holdDetail');
  return {
    show(hold) {
      const note = holdNote(hold, names, you);
      root.hidden = !note;
      if (!note) return;
      head.textContent = note.headline;
      detail.textContent = note.detail;
      root.title = `${note.headline}: ${note.detail}`;
      root.classList.toggle('you', note.you);
    },
  };
}
