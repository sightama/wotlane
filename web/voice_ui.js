// ABOUTME: The page's voice chat controls: the Voice button and its line in the lobby panel, push to talk (hold V), open mic, per member
// ABOUTME: mutes kept by name, the speaking marks, the in-match badge, and the per-frame proximity loop. Off until the player turns it on.
import { MeshTransport } from './voice.js';
import { VoiceChat } from './voice_chat.js';
import { VoiceMixer } from './voice_mixer.js';
import { DEFAULT_SPACE, readPositions } from './voice_space.js';

const KEY = 'wotlane.voice';
const MAX_MUTED = 200;
const SPEAKING_LEVEL = 0.02;   // received RMS above which a member shows as speaking
const MARK_EVERY_MS = 250;
const RETRY_MS = 5000;   // asks for the relay credential again this much later when the server has none yet

function read(storage, key) {
  try { return storage?.getItem(KEY + key) ?? null; } catch { return null; }
}

// this browser's voice preferences: open mic (else push to talk), voice chat hidden (safe mode: a family browser), proximity on or off,
// and the radii (game units) when both are numbers with near inside far
export function voicePrefs(storage) {
  const space = { ...DEFAULT_SPACE };
  if (read(storage, 'Proximity') === '0') space.proximity = false;
  const near = Number(read(storage, 'Near') ?? space.near), far = Number(read(storage, 'Far') ?? space.far);
  if (near > 0 && far > near && Number.isFinite(far)) Object.assign(space, { near, far });
  return { openMic: read(storage, 'OpenMic') === '1', hidden: read(storage, 'Hidden') === '1', space };
}

// the push-to-talk key (a native key name: V is in no default bind; the world vote skips it, web/front.js)
export const TALK_KEY = 'V';

// the push-to-talk key, unless the player is typing in a field or holds a modifier (a shortcut)
export function isTalkKey(e) {
  if (e.code !== 'Key' + TALK_KEY || e.ctrlKey || e.metaKey || e.altKey) return false;
  const t = e.target ?? {};
  return !(t.isContentEditable || ['INPUT', 'TEXTAREA', 'SELECT'].includes(t.tagName));
}

// the names this browser muted (names are not unique across the internet: a convenience, not a protection)
export function loadMuted(storage) {
  try {
    const list = JSON.parse(read(storage, 'Muted') ?? '[]');
    return new Set(Array.isArray(list) ? list.filter((n) => typeof n === 'string').slice(0, MAX_MUTED) : []);
  } catch {
    return new Set();
  }
}

export function saveMuted(storage, names) {
  try { storage?.setItem(KEY + 'Muted', JSON.stringify([...names].slice(-MAX_MUTED))); } catch { /* not kept */ }
}

const REASONS = { blocked: 'The microphone is blocked in this browser: you can listen, not talk.', 'no mic': 'No microphone found: you can listen, not talk.', 'mic error': 'The microphone did not start: you can listen, not talk.' };

// Mounts the controls on the page. `client`: the lobby connection; `me`: this player's name; `onMembers()`: rebuilds the member rows (the
// mute buttons come from memberControls). Returns { memberControls(name), setMatch(names, you), stop(), destroy() }
export function mountVoice({ doc, win, client, me, storage, onMembers = () => {} }) {
  const $ = (id) => doc.getElementById(id);
  const button = $('voiceToggle'), note = $('voiceNote'), openMicBox = $('voiceOpenMic'), badge = $('voiceBadge');
  let prefs = voicePrefs(storage);
  const muted = loadMuted(storage);
  // every listener this mount adds goes with destroy(): a page that leaves and joins again mounts afresh, and must not run two sessions
  const mounted = new AbortController();
  const on = (target, type, fn, capture = false) => target.addEventListener(type, fn, { capture, signal: mounted.signal });
  let retry = 0;
  let chat = null, mixer = null, ctx = null, mic = false, frame = 0, marks = 0, unsupported = false;
  let lobbyOff = false;   // the lobby's owner turned voice off for it (SET voice=0)
  let hidden = prefs.hidden;   // safe mode: this browser hides voice chat until the player shows it again
  const intro = note.textContent;
  let match = null;   // the match's seats, kept for a voice turned on during it
  openMicBox.checked = prefs.openMic;
  $('voicePanel').hidden = !win.RTCPeerConnection;

  const show = () => {
    button.textContent = chat ? 'Voice chat: on' : 'Voice chat: off';
    button.setAttribute('aria-pressed', chat ? 'true' : 'false');
    button.disabled = unsupported || lobbyOff;
    $('voiceControls').hidden = hidden;
    $('voiceShow').hidden = !hidden;
    const talk = !mic ? 'listening only' : chat?.openMic ? 'open mic' : chat?.talking ? 'talking' : 'hold V to talk';
    badge.hidden = !chat;
    badge.textContent = `Voice: ${talk}`;
    badge.classList.toggle('talking', !!(mic && (chat?.talking || chat?.openMic)));
  };

  const loop = () => {
    frame = win.requestAnimationFrame(loop);
    if (!chat) return;
    chat.tick(readPositions((i) => win.Module?._wotm_web_voice?.(i)), prefs.space);
    const now = win.performance.now();
    if (now - marks < MARK_EVERY_MS) return;
    marks = now;
    for (const li of $('members').children) {
      const name = li.dataset.name;
      li.toggleAttribute('data-speaking', name !== me && (mixer?.level(name) ?? 0) > SPEAKING_LEVEL);
    }
  };

  async function start() {
    ctx = new win.AudioContext({ latencyHint: 'interactive' });
    ctx.resume?.();   // inside the click: the autoplay policy lets it run
    mixer = new VoiceMixer(ctx, {
      attach: (stream) => {
        const el = doc.createElement('audio');
        el.muted = true;   // never heard: it only makes Chrome feed the stream to the graph
        el.srcObject = stream;
        el.hidden = true;
        doc.body.append(el);
        el.play?.().catch(() => {});
        return el;
      },
    });
    chat = new VoiceChat({
      lobby: client, me, mixer,
      makeTransport: (o) => new MeshTransport({ ...o, RTCPeerConnection: win.RTCPeerConnection }),
      getMic: () => win.navigator.mediaDevices.getUserMedia({ audio: { echoCancellation: true, noiseSuppression: true, autoGainControl: true } })
        .then((s) => s.getAudioTracks()[0]),
    });
    for (const name of muted) chat.muted.add(name);
    if (match) chat.setMatch(match);
    chat.setOpenMic(openMicBox.checked);
    client.onVoice = (v) => chat?.voice(v);
    show();
    const state = await chat.start();
    mic = state.mic;
    note.textContent = state.mic ? (chat.openMic ? 'Open mic: everyone in range hears you. Headphones recommended.' : 'Hold V to talk. Headphones recommended.')
      : REASONS[state.reason];
    show();
    onMembers();
    frame ||= win.requestAnimationFrame(loop);
  }

  function stop() {
    chat?.stop();
    chat = null;
    mic = false;
    ctx?.close?.();
    ctx = null;
    mixer = null;
    win.cancelAnimationFrame(frame);
    frame = 0;
    note.textContent = intro;
    show();
    onMembers();
  }

  client.onVoiceError = (text) => {
    if (/^(unknown command: VOICE|voice is not available)/.test(text)) {
      unsupported = true;
      stop();
      note.textContent = 'Voice chat is not available on this server.';
      return show();
    }
    note.textContent = win.friendlyError?.(text) ?? text;
    if (/^voice: the relay is not ready/.test(text)) {   // the server is still fetching it
      win.clearTimeout(retry);
      retry = win.setTimeout(() => { if (chat) client.voiceOn(); }, RETRY_MS);
    }
  };
  on(button, 'click', () => (chat ? stop() : start()));
  const setHidden = (on) => {
    hidden = on;
    try { storage?.setItem(KEY + 'Hidden', on ? '1' : '0'); } catch { /* not kept */ }
    if (on) stop();
    show();
  };
  on($('voiceHide'), 'click', () => setHidden(true));
  on($('voiceShow'), 'click', () => setHidden(false));
  on(openMicBox, 'change', () => {
    try { storage?.setItem(KEY + 'OpenMic', openMicBox.checked ? '1' : '0'); } catch { /* not kept */ }
    chat?.setOpenMic(openMicBox.checked);
    show();
  });
  const key = (down) => (e) => {
    if (!chat || !isTalkKey(e)) return;
    if (chat.talking !== down) chat.talk(down);
    show();
  };
  on(win, 'keydown', key(true), true);
  on(win, 'keyup', key(false), true);
  on(win, 'blur', () => { if (chat?.talking) { chat.talk(false); show(); } });   // a release the page never saw
  on(win, 'storage', () => { prefs = voicePrefs(storage); });   // the radii or a switch changed in another tab (read once, not per frame)
  show();

  // read by tools/browser_mp_test/voice.mjs and the diagnostics: never an address
  win.wotmVoice = {
    state: () => ({ on: !!chat, mic, talking: !!chat?.talking, peers: chat?.transport.peers() ?? [] }),
    stats: () => chat?.transport.stats() ?? Promise.resolve([]),
    level: (name) => mixer?.level(name) ?? 0,
    heard: (name) => mixer?.heard(name) ?? 0,
    gain: (name) => mixer?.gainOf(name) ?? null,
  };

  return {
    // a mute toggle for another member's row while voice is on
    memberControls(name) {
      if (!chat || name === me) return [];
      const b = doc.createElement('button');
      const label = () => { b.textContent = chat?.isMuted(name) ? 'Unmute' : 'Mute'; };
      b.className = 'voiceMute';
      label();
      b.addEventListener('click', () => {
        const now = !chat.isMuted(name);
        chat.mute(name, now);
        if (now) muted.add(name);
        else muted.delete(name);
        saveMuted(storage, muted);
        label();
      });
      return [b];
    },
    // voice off and the page's listeners gone (the lobby was left)
    destroy() {
      stop();
      mounted.abort();
      win.clearTimeout(retry);
      client.onVoice = null;
      client.onVoiceError = null;
    },
    // the lobby's SETTINGS: voice allowed in it or turned off by its owner
    setLobbyVoice(on) {
      if (lobbyOff === !on) return;
      lobbyOff = !on;
      if (lobbyOff) stop();
      note.textContent = lobbyOff ? 'The lobby owner turned voice chat off.' : intro;
      show();
    },
    setMatch(names, you) {
      match = { names, you };
      chat?.setMatch(match);
    },
    stop,
  };
}
