// ABOUTME: The page's master volume: a GainNode between every node that connects to an AudioContext's destination and the destination
// ABOUTME: itself, so the game's sound (raylib's script processor, the sound worklet, the narrator) and the boot movies follow one slider, remembered per browser.

export const DEFAULT_LEVEL = 100;
// the localStorage key under front.js's remember/recall ('wotlane.' + KEY); the Settings page option VOLUME uses the same key
export const KEY = 'volume';

// a whole number 0 to 100; the default for anything that is not a number
export function clampLevel(v) {
  const n = Number(v);
  if (v === null || v === undefined || v === '' || !Number.isFinite(n)) return DEFAULT_LEVEL;
  return Math.min(100, Math.max(0, Math.round(n)));
}

// Wraps AudioNode.prototype.connect and disconnect: a connection to a context's destination goes to that context's master gain (one
// per context, made on first use, playing into the real destination) at level/100. The destination itself stays the browser's
// (maxChannelCount and the rest), and AudioContext is not touched (movies.js wraps it; Safari has only webkitAudioContext). Install
// before the game makes its context. `media`: elements whose .volume follows too (the boot movies' video). Gives
// { level, set(level), onChange(fn), gains } (gains: the master gains of the contexts still open, for checks)
export function installMasterVolume(win, { level = DEFAULT_LEVEL, media = [] } = {}) {
  let gains = [];
  const listeners = [];
  let current = clampLevel(level);
  const apply = () => {
    const g = current / 100;
    gains = gains.filter((gain) => gain.context?.state !== 'closed');
    for (const gain of gains) gain.gain.value = g;
    for (const m of media) if (m) m.volume = g;
  };
  const Node = win.AudioNode, Destination = win.AudioDestinationNode;
  if (Node?.prototype?.connect && Destination) {
    const masters = new WeakMap();   // context -> its master gain
    const connect = Node.prototype.connect, disconnect = Node.prototype.disconnect;
    const masterOf = (dest) => {
      const ctx = dest.context;
      let gain = masters.get(ctx);
      if (!gain) {
        gain = ctx.createGain();
        gain.gain.value = current / 100;
        connect.call(gain, dest);
        masters.set(ctx, gain);
        gains.push(gain);
      }
      return gain;
    };
    // a destination this page's volume sits on: a live context's own (an offline render bakes nothing in; a node of another context
    // is refused by the browser as it is)
    const Offline = win.OfflineAudioContext;
    const mastered = (node, to) => to instanceof Destination && to.context === node.context && !(Offline && to.context instanceof Offline);
    Node.prototype.connect = function (to, ...rest) {
      if (!mastered(this, to)) return connect.call(this, to, ...rest);
      connect.call(this, masterOf(to), ...rest);
      return to;   // what the caller passed, as the browser gives back
    };
    Node.prototype.disconnect = function (...args) {
      if (args.length && mastered(this, args[0]) && masters.has(args[0].context)) args[0] = masters.get(args[0].context);
      return disconnect.apply(this, args);
    };
  }
  apply();
  return {
    get level() { return current; },
    get gains() { return gains; },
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
