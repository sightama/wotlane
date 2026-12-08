// ABOUTME: Draws the world fight's vote on the next city over the game (index.html #vote): the line and one button per city with its
// ABOUTME: votes and the key that votes for it, placed among the touch controls where it covers none. front.js feeds it the view.
import { micSpot, spotRect, talkSpot } from './voice_keys.js';
import { voteLine } from './world.js';

const GAP = 4;   // pixels kept between the panel and a control
const EDGE = 8;   // pixels kept between the panel and a side of the screen
const MIN_STRIP = 200;   // the narrowest the one row shape gets (its buttons scroll sideways)
let drawnVote = '';   // what the panel's buttons show now: they are rebuilt only when it changes, so a press and the focus are not lost each second

// The first place for a w x h box, at one of the lefts `xs` (tried in order, each from the top of the screen down to `maxTop`), that keeps
// GAP from every rectangle in `taken` and stays on the screen: { left, top }, or null when there is none
export function freeSpot(vw, vh, taken, w, h, xs, maxTop = vh) {
  for (const left of xs) {
    for (let top = GAP; top + h <= vh - GAP && top <= maxTop; top += 2) {
      const r = { left, top, right: left + w, bottom: top + h };
      if (!taken.some((t) => r.left < t.right + GAP && t.left < r.right + GAP && r.top < t.bottom + GAP && t.top < r.bottom + GAP)) return { left, top };
    }
  }
  return null;
}

// Where the vote goes on the touch controls, never on the stick's side (the stick starts wherever the thumb lands in `stick`, its zone):
// the three column grid in the face buttons' third of the screen; else the same with 32px buttons; else one slim row at the top edge (the
// top quarter, anywhere across, the face buttons' side first), as wide as it fits from its content's width down. `sizes` are the shapes' measured { w, h } (grid,
// compact, strip). With no free place at all, the narrowest row at the top on the face buttons' side. Returns { layout, left, top, width, height }
export function votePlace(vw, vh, taken, stick, mirror, sizes) {
  const blocked = [...taken, stick];
  const faceLeft = (w) => (mirror ? EDGE : vw - EDGE - w);
  for (const layout of ['grid', 'compact']) {
    const { w, h } = sizes[layout];
    const spot = freeSpot(vw, vh, blocked, w, h, [faceLeft(w)]);
    if (spot) return { layout, ...spot, width: w, height: h };
  }
  const h = sizes.strip.h;
  for (let w = Math.min(sizes.strip.w, vw - 2 * EDGE); w >= MIN_STRIP; w -= 20) {
    const lefts = [];
    for (let x = 0; x <= vw - 2 * EDGE - w; x += 8) lefts.push(mirror ? EDGE + x : vw - EDGE - w - x);
    const spot = freeSpot(vw, vh, blocked, w, h, lefts, vh / 4);
    if (spot) return { layout: 'strip', ...spot, width: w, height: h };
  }
  return { layout: 'strip', left: faceLeft(MIN_STRIP), top: GAP, width: MIN_STRIP, height: h };
}

// What the vote must leave uncovered: the touch controls as drawn (any size, moved by hand), the counter, and the spots of the touch TALK
// and MIC buttons (web/voice_keys.js) even while voice chat is off, so turning it on mid-vote finds them free
function takenRects(doc, overlay) {
  const els = [...doc.querySelectorAll('#touchpad .tp-ctl'), doc.getElementById('kd')];
  const shown = els.filter((e) => e && !e.hidden).map((e) => e.getBoundingClientRect()).filter((r) => r.width > 0 && r.height > 0);
  const mirror = !!overlay.settings?.mirror, vw = doc.defaultView.innerWidth;
  const voice = [talkSpot(mirror), micSpot(mirror)].map((spot) => spotRect(spot, vw, overlay.u))
    .map((r) => ({ left: r.left, top: r.top, right: r.left + r.width, bottom: r.top + r.height }));
  return [...shown, ...voice];
}

// Measures the panel in each shape (index.html: grid, compact, strip), places it with votePlace and keeps the chosen shape
function placeAmongControls(doc, panel, overlay) {
  const vw = doc.defaultView.innerWidth, vh = doc.defaultView.innerHeight;
  const third = vw / 3 - 2 * EDGE;
  const shape = (layout, width) => {
    panel.classList.toggle('compact', layout === 'compact');
    panel.classList.toggle('strip', layout === 'strip');
    panel.style.width = width === null ? '' : `${width}px`;
  };
  const sizes = {};
  for (const layout of ['grid', 'compact']) {
    shape(layout, third);
    sizes[layout] = { w: third, h: panel.offsetHeight };
  }
  shape('strip', null);
  sizes.strip = { w: panel.offsetWidth, h: panel.offsetHeight };
  const p = votePlace(vw, vh, takenRects(doc, overlay), overlay.zoneLeft.getBoundingClientRect(), !!overlay.settings?.mirror, sizes);
  shape(p.layout, p.width);
  Object.assign(panel.style, { left: `${p.left}px`, top: `${p.top}px` });
}

// Shows `view` (null hides the panel); a press on a city calls onPick(choice, event). While the touch controls show (web/touch.js) the
// panel is placed among them (placeAmongControls); index.html places it otherwise
export function drawVotePanel(doc, view, onPick) {
  const $ = (id) => doc.getElementById(id);
  const panel = $('vote');
  panel.hidden = !view;
  if (!view) {
    drawnVote = '';
    return;
  }
  const overlay = doc.defaultView?.wotTouch?.overlay;
  const touch = !!overlay?.visible;
  panel.classList.toggle('touch', touch);
  $('voteLine').textContent = voteLine(view, { touch });
  const key = JSON.stringify(view.choices);
  if (key !== drawnVote) {
    drawnVote = key;
    $('voteChoices').replaceChildren(...view.choices.map((c) => {
      const b = doc.createElement('button');
      b.type = 'button';
      b.textContent = `${c.name} ${c.votes}`;
      b.className = (c.mine ? 'mine ' : '') + (c.leading ? 'leading' : '');
      b.setAttribute('aria-pressed', String(c.mine));
      if (c.key) {
        b.dataset.key = c.key;   // drawn before the name (index.html), outside the text
        b.setAttribute('aria-keyshortcuts', c.key);
        b.title = `Press ${c.key}`;
      }
      b.addEventListener('click', (e) => onPick(c, e));
      return b;
    }));
  }
  if (touch) placeAmongControls(doc, panel, overlay);
  else {
    panel.classList.remove('compact', 'strip');
    panel.removeAttribute('style');
  }
}
