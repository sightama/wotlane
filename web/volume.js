// ABOUTME: The page's master volume: every AudioContext the page makes plays through one GainNode at the chosen level, so the game's
// ABOUTME: sound (raylib's script processor, the sound worklet, the narrator) and the boot movies follow a single slider, remembered per browser.

export const DEFAULT_LEVEL = 100;
// the localStorage key under front.js's remember/recall ('wotlane.' + KEY); the Settings page option VOLUME uses the same key
export const KEY = 'volume';

// a whole number 0 to 100; the default for anything that is not a number
export function clampLevel(v) {
  const n = Number(v);
  if (v === null || v === undefined || v === '' || !Number.isFinite(n)) return DEFAULT_LEVEL;
  return Math.min(100, Math.max(0, Math.round(n)));
}

// Wraps win.AudioContext so each context's `destination` is a gain at level/100 that plays into the real output: nodes that connect
// to ctx.destination (raylib's ScriptProcessorNode, the sound worklet's gain) go through it without knowing. Install before the game
// makes its context; composes with other wrappers of AudioContext (movies.js installAudioHold). `media`: elements whose .volume
// follows too (the boot movies' video). Gives { level, set(level), onChange(fn) }.
export function installMasterVolume(win, { level = DEFAULT_LEVEL, media = [] } = {}) {
  const gains = [];
  const listeners = [];
  let current = clampLevel(level);
  const apply = () => {
    const g = current / 100;
    for (const gain of gains) gain.gain.value = g;
    for (const m of media) m.volume = g;
  };
  const Native = win.AudioContext ?? win.webkitAudioContext;
  if (Native) {
    const realDestination = Object.getOwnPropertyDescriptor(win.BaseAudioContext?.prototype ?? Native.prototype, 'destination')?.get;
    win.AudioContext = class extends Native {
      constructor(...args) {
        super(...args);
        const gain = this.createGain();
        gain.gain.value = current / 100;
        gain.connect(realDestination ? realDestination.call(this) : super.destination);
        gains.push(gain);
        Object.defineProperty(this, 'destination', { value: gain, configurable: true });
      }
    };
  }
  apply();
  return {
    get level() { return current; },
    set(level) {
      const next = clampLevel(level);
      if (next === current) return;
      current = next;
      apply();
      for (const fn of listeners) fn(current);
    },
    onChange(fn) { listeners.push(fn); },
  };
}
