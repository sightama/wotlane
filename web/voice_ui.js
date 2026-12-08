// ABOUTME: The page's voice chat controls: the Voice button and its line in the lobby panel, push to talk (a key, a controller button, a held
// ABOUTME: button) or open mic, the Voice tab of Settings, mutes, the in-match badge, talk and mic buttons, and the per-frame proximity loop.
import { MeshTransport } from './voice.js';
import { VoiceChat } from './voice_chat.js';
import { VoiceMixer } from './voice_mixer.js';
import { DEFAULT_SPACE, readPositions } from './voice_space.js';
import {
  GAME_PAD_BUTTONS, PAD_BUTTON_NAMES, TOUCH_PAD_ID, gameKeys, isTalkKey, isTalkRelease, padButtonLabel, padTalkHeld, parsePadButton, parseTalkCode,
  talkKeyLabel, talkKeyProblem,
} from './voice_keys.js';
import { keyNameOfCode, readBinds } from './keybinds.js';
import { voicePlaces } from './touch_room.js';

const KEY = 'wotlane.voice';
const MAX_MUTED = 200;
const SPEAKING_LEVEL = 0.02;   // received RMS above which a member shows as speaking
const MARK_EVERY_MS = 250;

function read(storage, key) {
  try { return storage?.getItem(KEY + key) ?? null; } catch { return null; }
}

// this browser's voice preferences: open mic (else push to talk), voice chat hidden (safe mode: a family browser), declined (the player
// refused the microphone or turned voice off: joining does not turn it on by itself), the push-to-talk key
// (a KeyboardEvent.code) and controller button (a standard button number, or null), proximity on or off, and the radii (game units) when
// both are numbers with near inside far
export function voicePrefs(storage) {
  const space = { ...DEFAULT_SPACE };
  if (read(storage, 'Proximity') === '0') space.proximity = false;
  const near = Number(read(storage, 'Near') ?? space.near), far = Number(read(storage, 'Far') ?? space.far);
  if (near > 0 && far > near && Number.isFinite(far)) Object.assign(space, { near, far });
  return {
    openMic: read(storage, 'OpenMic') === '1', hidden: read(storage, 'Hidden') === '1', declined: read(storage, 'Declined') === '1',
    talkCode: parseTalkCode(read(storage, 'TalkKey')), padButton: parsePadButton(read(storage, 'PadButton')), space,
  };
}

// whether joining a lobby or the world turns voice on by itself and asks for the microphone: not in safe mode (`hidden`), not after the
// player refused or turned voice off (`declined`), not where the lobby has voice off or the browser has no voice, and not when the browser's
// microphone permission is 'denied' (it would refuse without asking)
export function autoVoiceStart({ hidden, declined, lobbyOff, supported, permission }) {
  return !hidden && !declined && !lobbyOff && supported && permission !== 'denied';
}

// the toast once voice turned on by itself: how to talk (`touchFirst`: a phone, where TALK talks and MIC mutes), or that the player still
// hears others; a player who chose open mic starts muted (start), so nothing is sent before they act
export function voiceToast(state, prefs, touchFirst) {
  if (!state.mic) return state.reason === 'blocked' ? 'Mic blocked: you can still hear others' : 'No microphone found: you can still hear others';
  if (prefs.openMic) return `Voice on, mic muted (open mic): press ${touchFirst ? 'MIC' : 'Mute mic'} to unmute`;
  return `Voice on: hold ${touchFirst ? 'TALK' : talkKeyLabel(prefs.talkCode)} to talk`;
}

// the presses that let a voice turned on by itself start its audio: a mouse press or a key, and on a phone the end of a tap or its click
// (Safari and Chrome on a phone take a touch's pointerdown as no user activation)
export const WAKE_EVENTS = ['pointerdown', 'keydown', 'touchend', 'click'];

// the event a page's voice controls send each other when a preference changes (another tab sends 'storage')
export const VOICE_EVENT = 'wotlane-voice';

// keeps a voice preference (`name`: OpenMic, TalkKey, PadButton, Declined) in this browser and tells this page's other voice controls
export function saveVoicePref(storage, win, name, value) {
  try { storage?.setItem(KEY + name, value); } catch { /* not kept */ }
  win.dispatchEvent(new win.CustomEvent(VOICE_EVENT));
}

// the talk key as the game names keys, for the world vote to skip (web/front.js); none when the game has no name for it
export function talkVoteKeys(storage) {
  const name = keyNameOfCode(voicePrefs(storage).talkCode);
  return name ? [name] : [];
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
  const button = $('voiceToggle'), note = $('voiceNote'), badge = $('voiceBadge'), hold = $('voiceHold'), talkButton = $('voiceTalk'), micButton = $('voiceMic');
  const hud = $('voiceHud'), sheet = $('voiceSheet'), menuButton = $('voiceMenu'), sheetToggle = $('voiceSheetToggle');
  const modeBoxes = [...doc.querySelectorAll('input[name="voiceMode"], input[name="voiceModeHud"]')];
  let prefs = voicePrefs(storage);
  const muted = loadMuted(storage);
  // every listener this mount adds goes with destroy(): a page that leaves and joins again mounts afresh, and must not run two sessions
  const mounted = new AbortController();
  const on = (target, type, fn, capture = false) => target.addEventListener(type, fn, { capture, signal: mounted.signal });
  let chat = null, mixer = null, ctx = null, mic = false, frame = 0, marks = 0, unsupported = false;
  let lobbyOff = false;   // the lobby's owner turned voice off for it (SET voice=0)
  let hidden = prefs.hidden;   // safe mode: this browser hides voice chat until the player shows it again
  const intro = note.textContent;
  let match = null;   // the match's seats, kept for a voice turned on during it
  let gone = false;   // destroyed: the lobby was left
  const held = new Set();   // what holds push to talk down: 'key', 'pad', the lobby's hold button, the touch TALK button
  $('voicePanel').hidden = !win.RTCPeerConnection;

  // the touch buttons take their spots while the touch controls show (web/touch.js), in the controls' own unit
  const touch = () => win.wotTouch?.overlay;
  const talkHint = () => `hold ${touch()?.visible ? 'TALK' : talkKeyLabel(prefs.talkCode)} to talk`;
  // a touch button at its place (web/touch_room.js), or hidden where the screen has no room for it
  const place = (el, r) => {
    if (!r) return void (el.hidden = true);
    const w = r.right - r.left;   // the label fits the width: VOICE, the longest, is about 4.4 letters of its font size wide
    Object.assign(el.style, { left: `${r.left}px`, top: `${r.top}px`, width: `${w}px`, height: `${r.bottom - r.top}px`, bottom: 'auto',
      fontSize: `${Math.min(14, Math.max(9, (w - 8) / 4.4))}px` });
  };
  // a label written only when it changes: a new text node under a press that is going on makes Safari drop its click (show() runs four times
  // a second, and on every press)
  const label = (el, text) => { if (el.textContent !== text) el.textContent = text; };
  const show = () => {
    label(button, chat ? 'Voice chat: on' : 'Voice chat: off');
    button.setAttribute('aria-pressed', chat ? 'true' : 'false');
    button.disabled = sheetToggle.disabled = unsupported || lobbyOff;
    label(sheetToggle, chat ? 'Turn voice off' : 'Turn voice on');
    hud.hidden = gone || hidden || !win.RTCPeerConnection;
    if (hud.hidden) sheet.hidden = true;
    menuButton.setAttribute('aria-expanded', String(!sheet.hidden));
    $('voiceControls').hidden = hidden;
    $('voiceShow').hidden = !hidden;
    for (const box of modeBoxes) box.checked = box.value === (prefs.openMic ? 'open' : 'ptt');
    const talking = !!(mic && !chat?.micMuted && (chat?.talking || chat?.openMic));
    const talk = !mic ? 'listening only' : chat?.micMuted ? 'mic muted' : chat?.openMic ? 'open mic' : chat?.talking ? 'talking' : talkHint();
    badge.hidden = !chat;
    label(badge, `Voice: ${talk}`);
    badge.classList.toggle('talking', talking);
    const pushToTalk = !!(chat && mic && !chat.openMic);
    hold.hidden = !pushToTalk;
    hold.classList.toggle('talking', pushToTalk && chat.talking);
    const onTouch = !!touch()?.visible;
    talkButton.hidden = !(pushToTalk && onTouch);
    talkButton.classList.toggle('talking', pushToTalk && chat.talking && !chat.micMuted);
    micButton.hidden = !(chat && mic);
    const micText = chat?.micMuted ? 'Unmute mic' : 'Mute mic';
    micButton.setAttribute('aria-pressed', chat?.micMuted ? 'true' : 'false');
    micButton.classList.toggle('touch', onTouch);
    menuButton.classList.toggle('touch', onTouch);
    menuButton.hidden = false;   // until place() finds no room for it
    label(menuButton, onTouch ? 'VOICE' : 'Voice');
    if (onTouch) {
      const places = voicePlaces(doc, touch());
      if (!talkButton.hidden) place(talkButton, places.talk);
      if (!micButton.hidden) place(micButton, places.mic);
      place(menuButton, places.menu);
      label(micButton, chat?.micMuted ? 'MIC off' : 'MIC');
      // the menu opens over the controls of the face buttons' third, never over the stick's zone (it floats under the thumb), above or
      // below VOICE, where there is more room, so VOICE stays free to fold it (the menu scrolls when it is taller than that room)
      const width = win.innerWidth / 3 - 16, vh = win.innerHeight, voice = places.menu ?? { top: vh, bottom: vh };
      const above = voice.top - 4 - 8, below = vh - 8 - (voice.bottom + 4);
      Object.assign(sheet.style, { left: touch().settings?.mirror ? '8px' : `${win.innerWidth - 8 - width}px`, width: `${width}px`,
        ...(above >= below ? { top: 'auto', bottom: `${vh - voice.top + 4}px`, maxHeight: `${above}px` }
          : { top: `${voice.bottom + 4}px`, bottom: 'auto', maxHeight: `${below}px` }) });
    } else {
      label(micButton, micText);
      micButton.removeAttribute('style');
      menuButton.removeAttribute('style');
      sheet.removeAttribute('style');
    }
    sheet.classList.toggle('touch', onTouch);
    hud.classList.toggle('menu', !sheet.hidden);   // the open menu is drawn over TALK and the touch controls
  };

  // push to talk is down while anything holds it
  const setHeld = (source, down) => {
    if (held.has(source) === down) return;
    if (down) held.add(source);
    else held.delete(source);
    if (chat && chat.talking !== held.size > 0) chat.talk(held.size > 0);
    show();
  };

  // a button held to talk: down while a finger, the mouse or Space/Enter holds it
  const holdToTalk = (el, source) => {
    on(el, 'pointerdown', (e) => { e.preventDefault(); try { el.setPointerCapture(e.pointerId); } catch { /* already followed */ } setHeld(source, true); });
    for (const type of ['pointerup', 'pointercancel', 'lostpointercapture']) on(el, type, () => setHeld(source, false));
    on(el, 'keydown', (e) => { if ((e.key === ' ' || e.key === 'Enter') && !e.repeat) { e.preventDefault(); setHeld(source, true); } });
    on(el, 'keyup', (e) => { if (e.key === ' ' || e.key === 'Enter') setHeld(source, false); });
    on(el, 'blur', () => setHeld(source, false));
    on(el, 'contextmenu', (e) => e.preventDefault());   // a long press on a phone
  };

  const loop = () => {
    frame = win.requestAnimationFrame(loop);
    if (!chat) return;
    chat.tick(readPositions((i) => win.Module?._wotm_web_voice?.(i)), prefs.space);
    if (prefs.padButton !== null && !chat.openMic) setHeld('pad', padTalkHeld(win.navigator.getGamepads?.(), prefs.padButton));
    const now = win.performance.now();
    if (now - marks < MARK_EVERY_MS) return;
    marks = now;
    show();   // the touch controls come and go with the fight
    for (const li of $('members').children) {
      const name = li.dataset.name;
      li.toggleAttribute('data-speaking', name !== me && (mixer?.level(name) ?? 0) > SPEAKING_LEVEL);
    }
  };

  // `auto`: voice turned on by itself on joining; a toast says how to talk or that the microphone was refused
  async function start({ auto = false } = {}) {
    ctx = new win.AudioContext({ latencyHint: 'interactive' });
    ctx.resume?.().catch(() => {});   // inside the click: the autoplay policy lets it run (voice turned off at once closes it first)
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
    chat.setOpenMic(prefs.openMic);
    if (auto && prefs.openMic) chat.setMicMuted(true);   // never sending before the player acts: open mic turned on by itself starts muted
    client.onVoice = (v) => chat?.voice(v);
    show();
    const session = chat;
    const state = await session.start();
    if (chat !== session) return;   // turned off (or the lobby left) while the browser asked about the microphone
    mic = state.mic;
    if (state.reason === 'blocked') saveVoicePref(storage, win, 'Declined', '1');   // not asked again on the next join
    if (auto) win.wotTouch?.overlay?.toast(voiceToast(state, prefs, !win.matchMedia?.('(any-pointer: fine)').matches));
    note.textContent = state.mic ? noteFor() : REASONS[state.reason];
    show();
    onMembers();
    frame ||= win.requestAnimationFrame(loop);
  }

  function noteFor() {
    if (chat.openMic) return 'Open mic: everyone in range hears you. Headphones recommended.';
    const pad = prefs.padButton === null ? '' : `, ${PAD_BUTTON_NAMES[prefs.padButton]} on a controller`;
    return `Push to talk: hold ${talkKeyLabel(prefs.talkCode)}${pad}, or the Hold to talk button. Headphones recommended.`;
  }

  // the voice preferences changed in Settings, the voice line or another tab
  const prefsChanged = () => {
    prefs = voicePrefs(storage);
    if (chat) {
      chat.setOpenMic(prefs.openMic);
      if (mic) note.textContent = noteFor();
    }
    show();
  };

  function stop() {
    chat?.stop();
    chat = null;
    mic = false;
    held.clear();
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
  };
  // the player turns voice on or off: off is remembered (joining no longer turns it on), on forgets that
  const toggleByPlayer = () => {
    saveVoicePref(storage, win, 'Declined', chat ? '1' : '0');
    return chat ? stop() : start();
  };
  on(button, 'click', toggleByPlayer);
  on(sheetToggle, 'click', toggleByPlayer);
  const fold = () => { sheet.hidden = true; show(); };
  on(menuButton, 'click', () => { sheet.hidden = !sheet.hidden; show(); });
  on($('voiceSheetClose'), 'click', fold);
  // a press anywhere but the menu and VOICE folds the open menu (the press still does what it does there)
  on(doc, 'pointerdown', (e) => { if (!sheet.hidden && !sheet.contains(e.target) && !menuButton.contains(e.target)) fold(); }, true);
  on($('voiceSheetHide'), 'click', () => setHidden(true));
  // a voice turned on by itself after a reload has no click behind it: its audio starts on the player's first press
  const wake = () => { if (ctx?.state === 'suspended') ctx.resume?.().catch(() => {}); };   // closed meanwhile: nothing to wake
  for (const type of WAKE_EVENTS) on(win, type, wake, true);
  const setHidden = (on) => {
    hidden = on;
    try { storage?.setItem(KEY + 'Hidden', on ? '1' : '0'); } catch { /* not kept */ }
    if (on) stop();
    show();
  };
  on($('voiceHide'), 'click', () => setHidden(true));
  on($('voiceShow'), 'click', () => setHidden(false));
  for (const box of modeBoxes) on(box, 'change', () => saveVoicePref(storage, win, 'OpenMic', box.value === 'open' ? '1' : '0'));
  const letGo = () => { for (const s of [...held]) setHeld(s, false); };
  on(win, 'keydown', (e) => { if (chat && isTalkKey(e, prefs.talkCode)) setHeld('key', true); }, true);
  on(win, 'keyup', (e) => { if (isTalkRelease(e, prefs.talkCode)) setHeld('key', false); }, true);   // any release of the key lets go
  on(win, 'blur', letGo);   // a release the page never saw
  on(doc, 'visibilitychange', () => { if (doc.visibilityState === 'hidden') letGo(); });
  on(win, 'resize', show);   // the touch buttons take their places again at once
  on(win, 'storage', prefsChanged);   // the radii or a switch changed in another tab (read once, not per frame)
  on(win, VOICE_EVENT, prefsChanged);
  holdToTalk(hold, 'hold');
  holdToTalk(talkButton, 'touch');
  on(micButton, 'click', () => { chat?.setMicMuted(!chat.micMuted); show(); });
  show();

  // read by tools/browser_mp_test/voice.mjs and the diagnostics: never an address
  win.wotmVoice = {
    state: () => ({ on: !!chat, mic, audio: ctx?.state ?? null, talking: !!chat?.talking, micMuted: !!chat?.micMuted, micLive: !!chat?.track?.enabled, openMic: !!chat?.openMic, peers: chat?.transport.peers() ?? [] }),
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
    // voice on by itself, as the player joins, unless autoVoiceStart says no (the browser's microphone permission read first)
    async autoStart() {
      const permission = await win.navigator.permissions?.query({ name: 'microphone' }).then((p) => p.state).catch(() => 'prompt') ?? 'prompt';
      const p = voicePrefs(storage);
      if (gone || chat || !autoVoiceStart({ hidden, declined: p.declined, lobbyOff, supported: !!win.RTCPeerConnection && !unsupported, permission })) return;
      await start({ auto: true });
    },
    // voice off and the page's listeners gone (the lobby was left)
    destroy() {
      gone = true;
      stop();
      mounted.abort();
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

const CAPTURE_PAD_MS = 15000;   // how long the controller capture waits for a button

// Mounts the Voice tab of Settings (push to talk or open mic, the talk key, the controller talk button) and the Voice chat table of the
// Controls tab (web/controls.js voiceRows). `readText()`: resolves with settings.ini's text, whose keys the talk key may not take
export function mountVoiceSettings({ doc, win, storage, readText }) {
  const $ = (id) => doc.getElementById(id);
  const say = (text) => { $('voiceSettingsMsg').textContent = text; };
  const modeBoxes = [...doc.querySelectorAll('input[name="voiceModeSettings"]')];
  const keyButton = $('voiceTalkKey'), padButton = $('voicePadButton');
  const capturing = { key: false, pad: false };
  let stopCapture = () => {};
  let layoutMap;

  const render = () => {
    const prefs = voicePrefs(storage);
    const key = talkKeyLabel(prefs.talkCode, layoutMap);
    for (const box of modeBoxes) box.checked = box.value === (prefs.openMic ? 'open' : 'ptt');
    if (!capturing.key) keyButton.textContent = key;
    keyButton.setAttribute('aria-label', `Push-to-talk key: ${key}. Change`);
    if (!capturing.pad) padButton.textContent = padButtonLabel(prefs.padButton, GAME_PAD_BUTTONS);
    padButton.setAttribute('aria-label', `Push-to-talk controller button: ${padButtonLabel(prefs.padButton)}. Change`);
    $('voiceTalkKeyReset').disabled = prefs.talkCode === voicePrefs(null).talkCode;
    $('voicePadClear').disabled = prefs.padButton === null;
    const rows = win.voiceRows({ key, ...(prefs.padButton === null ? {} : { pad: PAD_BUTTON_NAMES[prefs.padButton] }) });
    const table = [...rows.keys, ...rows.pad.map(([d, h]) => [`${d}, controller`, h]), ...rows.touch.map(([d, h]) => [`${d}, touch screen`, h])];
    $('voiceTable').replaceChildren(...table.map((cells) => {
      const tr = doc.createElement('tr');
      tr.replaceChildren(...cells.map((t) => Object.assign(doc.createElement('td'), { textContent: t })));
      return tr;
    }));
  };

  // waits for the key to talk with; a key the game or the browser uses is refused and it keeps waiting (Esc cancels)
  async function captureKey() {
    stopCapture();
    capturing.key = true;
    stopCapture = () => { capturing.key = false; stopCapture = () => {}; render(); };
    const text = await readText().catch(() => '');
    if (!capturing.key) return;   // given up while the file was read
    const taken = gameKeys(win.CONTROLS, readBinds(text, win.CONTROLS));
    keyButton.textContent = 'Press a key…';
    say('Press the key you will hold to talk. Esc cancels.');
    const onKey = (e) => {
      e.preventDefault();
      e.stopPropagation();   // Esc must not also close the card
      if (e.repeat) return;
      if (e.code === 'Escape') return finish('');
      const problem = talkKeyProblem(e.code, taken, layoutMap);
      if (problem) return say(problem);
      saveVoicePref(storage, win, 'TalkKey', e.code);
      finish(`Hold ${talkKeyLabel(e.code, layoutMap)} to talk.`);
    };
    const finish = (message) => {
      win.removeEventListener('keydown', onKey, true);
      capturing.key = false;
      stopCapture = () => {};
      say(message);
      render();
    };
    win.addEventListener('keydown', onKey, true);
    stopCapture = () => finish('');
  }

  // waits for a controller button pressed after it starts (one already held is not it); Esc cancels
  function capturePad() {
    stopCapture();
    capturing.pad = true;
    padButton.textContent = 'Press a controller button…';
    say('Press the controller button you will hold to talk. Esc cancels.');
    const down = () => [...(win.navigator.getGamepads?.() ?? [])].filter((p) => p && p.id !== TOUCH_PAD_ID)
      .flatMap((p) => [...p.buttons].map((b, i) => (b.pressed && i < PAD_BUTTON_NAMES.length ? i : -1))).filter((i) => i >= 0);
    const before = new Set(down());
    const until = win.performance.now() + CAPTURE_PAD_MS;
    const timer = win.setInterval(() => {
      const now = down();
      for (const b of before) if (!now.includes(b)) before.delete(b);   // let go: pressing it again counts
      const fresh = now.find((b) => !before.has(b));
      if (fresh !== undefined) {
        saveVoicePref(storage, win, 'PadButton', String(fresh));
        const also = GAME_PAD_BUTTONS.has(fresh) ? ' It also does its own action in the game.' : ' Some browsers and apps (Game Bar, Steam) keep it for themselves: if it does nothing, pick any other button, which then also does its game action.';
        return finish(`Hold ${PAD_BUTTON_NAMES[fresh]} to talk.${also}`);
      }
      if (win.performance.now() > until) finish('No controller button came. Connect a controller, press any of its buttons, then try again.');
    }, 50);
    const onKey = (e) => {
      if (e.code !== 'Escape') return;
      e.preventDefault();
      e.stopPropagation();
      finish('');
    };
    const finish = (message) => {
      win.clearInterval(timer);
      win.removeEventListener('keydown', onKey, true);
      capturing.pad = false;
      stopCapture = () => {};
      say(message);
      render();
    };
    win.addEventListener('keydown', onKey, true);
    stopCapture = () => finish('');
  }

  for (const box of modeBoxes) box.addEventListener('change', () => saveVoicePref(storage, win, 'OpenMic', box.value === 'open' ? '1' : '0'));
  keyButton.addEventListener('click', () => (capturing.key ? stopCapture() : captureKey()));
  padButton.addEventListener('click', () => (capturing.pad ? stopCapture() : capturePad()));
  $('voiceTalkKeyReset').addEventListener('click', () => { stopCapture(); saveVoicePref(storage, win, 'TalkKey', voicePrefs(null).talkCode); say(''); });
  $('voicePadClear').addEventListener('click', () => { stopCapture(); saveVoicePref(storage, win, 'PadButton', ''); say(''); });
  win.addEventListener(VOICE_EVENT, render);
  win.addEventListener('storage', render);
  win.navigator.keyboard?.getLayoutMap?.().then((m) => { layoutMap = m; render(); }).catch(() => {});
  render();
}
