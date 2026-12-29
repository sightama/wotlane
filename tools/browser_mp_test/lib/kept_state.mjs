// ABOUTME: Decides from wotm_server's log whether a second watcher should have had the fight state kept from the first watcher's
// ABOUTME: join or a fresh one, and whether the server did that (watch.mjs).

const ASK = /send[s]? the fight's state at frame \d+/g;
const count = (text, re) => (text.match(re) ?? []).length;
const indexOf = (text, re, from = 0) => {
  const m = re.exec(text.slice(from));
  return m ? from + m.index : -1;
};

// `text`: the server log; `first`, `second`: the watchers' names. The state the first watcher got is the last one that arrived between
// its "watches the fight in progress" and the second watcher's join. It was kept for the second watcher if it had not expired by the
// second watcher's "reached the match" after its join: the server logs that line and attaches the watcher (its game asks for the state)
// in one handler. Kept: the watcher gets the kept state of that frame and the donors are not asked again. Expired: exactly one new
// ask and no kept state. One case shows no expiry line: when the server's tick has not dropped an old state yet, attaching the watcher
// drops it silently (wotm_net_server.cpp attachWatcher) and asks again, so a fresh ask with no expiry before it fails here.
// Returns { expired, ok, detail }
export function keptStateVerdict(text, { first, second }) {
  const fail = (detail) => ({ expired: false, ok: false, detail });
  const watched = indexOf(text, new RegExp(`${first} watches the fight in progress`));
  if (watched < 0) return fail(`${first} never watched the fight in progress`);
  const joined = indexOf(text, new RegExp(`${second} joined \\(watching\\)`));
  if (joined < 0) return fail(`${second} never joined`);
  if (joined < watched) return fail(`${second} joined before ${first} watched the fight in progress`);
  const frames = [...text.slice(watched, joined).matchAll(/the fight's state at frame (\d+) arrived/g)];
  if (!frames.length) return fail(`no state arrived between ${first} watching and ${second} joining`);
  const frame = frames.at(-1)[1];
  const reached = indexOf(text, new RegExp(`${second} reached the match`), joined);
  if (reached < 0) return fail(`${second} never reached the match`);
  const expiry = indexOf(text, new RegExp(`the kept state of frame ${frame} expired`), watched);
  const expired = expiry >= 0 && expiry < reached;
  const asks = count(text.slice(joined), ASK);
  const kept = /gets the kept state of frame (\d+)/.exec(text.slice(joined).split('\n').find((l) => l.includes(`${second} gets the kept state`)) ?? '');
  const ok = expired ? asks === 1 && !kept : kept?.[1] === frame && asks === 0;
  return { expired, ok, detail: `frame ${frame} ${expired ? 'expired before' : 'still kept when'} ${second}'s game connected; ${asks} new ask(s), ${kept ? `the kept state of frame ${kept[1]} given` : 'no kept state given'}` };
}
