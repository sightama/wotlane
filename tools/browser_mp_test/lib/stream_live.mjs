// ABOUTME: Helpers for stream_live.mjs that decide what it may check: where its lobby-only joiners may go, a page log that outlives its
// ABOUTME: reloads (wotmLog starts over on every load), whether the server's logs were read, when --shot may run, park-fill's last refusal.

const LIVE_HOST = 'playwotm.com';

// seats-full's and park-fill's joiners use net_lobby.py, whose default lobby is the shared game server: right for the live site, wrong for any other.
// Returns why the run is refused, or '' when it may go on.
export function lobbyRefusal({ scenario, url, serverLog, lobby }) {
  if (!['seats-full', 'park-fill'].includes(scenario) || lobby) return '';
  if (serverLog || new URL(url).hostname !== LIVE_HOST)
    return `${scenario} against ${new URL(url).host} needs --lobby <host:port> (its server's TCP lobby): without it the joiners go to the shared game server`;
  return '';
}

// A page's log across its loads. update() takes each read of wotmLog (null when the read failed: the last text stays); loaded() is
// called on every main-frame load, so the text before a reload is kept and the reloads are counted (a load before any log is not one).
export class PageLog {
  #past = [];
  #current = '';
  #reloads = 0;
  update(text) {
    if (text !== null && text !== undefined) this.#current = text;
  }
  loaded() {
    if (this.#current || this.#past.length) this.#reloads++;
    if (this.#current) this.#past.push(this.#current);
    this.#current = '';
  }
  get reloads() {
    return this.#reloads;
  }
  text() {
    return [...this.#past, this.#current].filter(Boolean).join('\n');
  }
}

// --shot: a screenshot of the thin spectator's page, which only the join scenario opens. Returns why the run is refused, or '' when it
// may go on
export function shotRefusal({ scenario, shot }) {
  if (shot === undefined) return '';
  if (!shot) return '--shot needs a .png path after it';
  if (scenario !== 'join') return `--shot is taken from the thin spectator, which only --check join opens (not ${scenario})`;
  if (!/\.png$/i.test(shot)) return `--shot writes a PNG: give it a .png path (got ${shot})`;
  return '';
}

// whether the server's side was read: at least one line names this run's tag (a failed read gives its error text, a wrong tag nothing)
export function serverLogsRead(text, tag) {
  return text.split('\n').some((l) => l.includes(tag) && !l.startsWith("(the server's logs could not be read"));
}

// whether park-fill's last lobby joiner got the right refusal, given `players`, the world's places this run's players hold (M1, the
// browser joiner and the seated lobby joiners). The server says world-full once every place is held (wotm_net_server.cpp admitError
// counts the held places first) and world-busy while a joiner's seat is still held by no player, so each is right only in its case
export function lastJoinerRefused({ refusal, players, places = 8 }) {
  if (players >= places) return new RegExp(`world-full all ${places} places`).test(refusal);
  return /world-busy[^\n]*the seats a joiner can take are all held/.test(refusal);
}
