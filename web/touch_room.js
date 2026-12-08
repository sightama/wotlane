// ABOUTME: What a phone's screen keeps clear among the touch controls, as rectangles: the controls and the kill counter as drawn, the stick's
// ABOUTME: zone with its resting circle, and the voice buttons' places (face buttons' third). Things placed over the game avoid them.
import { voiceButtonRects, voteRooms } from './voice_keys.js';

const box = (r) => ({ left: r.left, top: r.top, right: r.right, bottom: r.bottom });
const drawn = (els) => els.filter((e) => e && !e.hidden).map((e) => box(e.getBoundingClientRect())).filter((r) => r.right > r.left && r.bottom > r.top);

// the touch controls and the counter as drawn (any size, moved by hand), the stick's zone and its circle (`overlay`: web/touch.js's)
export function touchControlRects(doc, overlay) {
  return drawn([...doc.querySelectorAll('#touchpad .tp-ctl'), doc.getElementById('kd'), overlay.zoneLeft, overlay.sticks?.left?.el]);
}

// where the touch TALK, MIC and VOICE buttons go (web/voice_keys.js voiceButtonRects): in the face buttons' third, clear of the controls,
// leaving the world vote one of its rooms (its grid, its 32px grid or its slim row) where they fit elsewhere
export function voicePlaces(doc, overlay) {
  const vw = doc.defaultView.innerWidth, vh = doc.defaultView.innerHeight, mirror = !!overlay.settings?.mirror;
  const taken = touchControlRects(doc, overlay);
  return voiceButtonRects({ vw, vh, u: overlay.u, taken, mirror, keep: voteRooms(vw, vh, taken, mirror) });
}

// everything a panel placed among the touch controls must leave clear: the controls, the stick's side, the counter and the voice buttons'
// places, even while voice chat is off (turned on later, it finds them free)
export function reservedRects(doc, overlay) {
  return [...touchControlRects(doc, overlay), ...Object.values(voicePlaces(doc, overlay)).filter(Boolean)];
}
