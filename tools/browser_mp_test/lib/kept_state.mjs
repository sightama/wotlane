// ABOUTME: Decides from wotm_server's log whether a second watcher should have had the fight state kept from the first watcher's
// ABOUTME: join or a fresh one, and whether the server did that (watch.mjs).

const lineAt = (text, re, from = 0) => {
  const m = re.exec(text.slice(from));
  return m ? { at: from + m.index, m } : null;
};
const count = (text, re) => (text.match(re) ?? []).length;
const ASK = /send[s]? the fight's state at frame \d+/g;

// `text`: the server log; `watcher`: the second watcher's name. The state the first watcher got is the first one that arrived after a
// watcher watched the fight in progress (W1's line comes first). It was kept for the second watcher if it had not expired by the
// second watcher's "reached the match" after its join: its game asks for the state then. Kept: the watcher gets the kept state and
// the donors are not asked again. Expired: exactly one new ask and no kept state. Returns { expired, ok, detail }
export function keptStateVerdict(text, watcher) {
  const firstWatch = lineAt(text, /watches the fight in progress/);
  const arrived = lineAt(text, /the fight's state at frame (\d+) arrived/, firstWatch?.at ?? 0);
  const joined = lineAt(text, new RegExp(`${watcher} joined \\(watching\\)`));
  const reached = joined && lineAt(text, new RegExp(`${watcher} reached the match`), joined.at);
  const asksFrom = joined?.at ?? text.length;
  const asks = count(text.slice(asksFrom), ASK);
  const gotKept = new RegExp(`${watcher} gets the kept state of frame`).test(text.slice(asksFrom));
  const expiry = arrived && lineAt(text, new RegExp(`the kept state of frame ${arrived.m[1]} expired`), arrived.at);
  const expired = !!expiry && expiry.at < (reached?.at ?? text.length);
  const ok = expired ? asks === 1 && !gotKept : gotKept && asks === 0;
  const frame = arrived ? `frame ${arrived.m[1]}` : 'no state';
  return { expired, ok, detail: `${frame} ${expired ? 'expired before' : 'still kept when'} ${watcher}'s game connected; ${asks} new ask(s), ${gotKept ? '' : 'no '}kept state given` };
}
