// ABOUTME: Draws the world fight's vote on the next city over the game (index.html #vote): the line and one button per city with its
// ABOUTME: votes and the key that votes for it, placed among the touch controls where it covers none. front.js feeds it the view.
import { reservedRects } from './touch_room.js';
import { voteLine } from './world.js';

const GAP = 4;   // pixels kept between the panel and a control
const EDGE = 8;   // pixels kept between the panel and a side of the screen
const MIN_STRIP = 200;   // the narrowest the one row shape gets (its buttons scroll sideways)
let drawnVote = '';   // what the panel's buttons show now: they are rebuilt only when it changes, so a press and the focus are not lost each second
let listOpen = false;   // the folded vote's cities are open (a tap on its Vote button)
let lastDraw = null;   // the last drawVotePanel call, drawn again when the Vote button opens or folds the cities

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
// compact, strip, button). Where none fits, a small Vote button (layout 'button', `sizes.button`) in the first free place of the face buttons'
// third, from its outer edge inward, that opens the cities (foldedListPlace). With no free place at all, the narrowest row at the top on the
// face buttons' side. Returns { layout, left, top, width, height }
export function votePlace(vw, vh, taken, stick, mirror, sizes) {
  const blocked = [...taken, stick];
  const faceLeft = (w) => (mirror ? EDGE : vw - EDGE - w);
  for (const layout of ['grid', 'compact']) {
    const { w, h } = sizes[layout];
    const spot = freeSpot(vw, vh, blocked, w, h, [faceLeft(w)]);
    if (spot) return { layout, ...spot, width: w, height: h };
  }
  const h = sizes.strip.h;
  // as wide as it fits, in 20 pixel steps from its own width, and last exactly MIN_STRIP (the voice buttons keep a room that wide for it)
  const widths = [];
  for (let w = Math.min(sizes.strip.w, vw - 2 * EDGE); w > MIN_STRIP; w -= 20) widths.push(w);
  for (const w of [...widths, MIN_STRIP]) {
    const lefts = [];
    for (let x = 0; x <= vw - 2 * EDGE - w; x += 8) lefts.push(mirror ? EDGE + x : vw - EDGE - w - x);
    const spot = freeSpot(vw, vh, blocked, w, h, lefts, vh / 4);
    if (spot) return { layout: 'strip', ...spot, width: w, height: h };
  }
  if (sizes.button) {
    const { w: bw, h: bh } = sizes.button;
    const lefts = [];
    for (let x = 0; x <= vw / 3 - 2 * EDGE - bw; x += 4) lefts.push(mirror ? EDGE + x : vw - EDGE - bw - x);
    const spot = freeSpot(vw, vh, blocked, bw, bh, lefts);
    if (spot) return { layout: 'button', ...spot, width: bw, height: bh };
  }
  return { layout: 'strip', left: faceLeft(MIN_STRIP), top: GAP, width: MIN_STRIP, height: h };
}

// Where the folded vote's cities open (`size`: the grid's measured { w, h }): over the controls of the face buttons' third, from its top,
// never the stick's zone (`stick`, on the other side) for longer than a tap. Returns { left, top, width, height }
export function foldedListPlace(vw, vh, stick, mirror, size) {
  const width = Math.min(size.w, vw / 3 - 2 * EDGE), height = Math.min(size.h, vh - 2 * GAP);
  const left = mirror ? EDGE : vw - EDGE - width;
  return { left: mirror ? Math.min(left, stick.left - width - GAP) : Math.max(left, stick.right + GAP), top: GAP, width, height };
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
  panel.classList.remove('button', 'open');   // folded, the panel is not drawn and would measure nothing
  for (const layout of ['grid', 'compact']) {
    shape(layout, third);
    sizes[layout] = { w: third, h: panel.offsetHeight };
  }
  shape('strip', null);
  sizes.strip = { w: panel.offsetWidth, h: panel.offsetHeight };
  const open = doc.getElementById('voteOpen');
  open.hidden = false;
  open.style.visibility = 'hidden';   // measured, not seen
  sizes.button = { w: open.offsetWidth, h: open.offsetHeight };
  open.style.visibility = '';
  // what the vote leaves uncovered: the touch controls as drawn, the counter, the stick's side and the TALK, MIC and VOICE places
  const stick = overlay.zoneLeft.getBoundingClientRect(), mirror = !!overlay.settings?.mirror;
  const p = votePlace(vw, vh, reservedRects(doc, overlay), stick, mirror, sizes);
  const folded = p.layout === 'button';
  open.hidden = !folded;
  panel.classList.toggle('button', folded);
  panel.classList.toggle('open', folded && listOpen);
  open.setAttribute('aria-expanded', String(folded && listOpen));
  if (!folded) {
    shape(p.layout, p.width);
    return Object.assign(panel.style, { left: `${p.left}px`, top: `${p.top}px` });
  }
  Object.assign(open.style, { left: `${p.left}px`, top: `${p.top}px` });
  const list = foldedListPlace(vw, vh, stick, mirror, sizes.grid);
  shape('grid', list.width);
  Object.assign(panel.style, { left: `${list.left}px`, top: `${list.top}px` });
}

// the folded vote's Vote button: a tap opens the cities, a second tap folds them
function wireVoteOpen(doc) {
  const open = doc.getElementById('voteOpen');
  if (open.dataset.wired) return;
  open.dataset.wired = '1';
  open.addEventListener('click', () => {
    listOpen = !listOpen;
    if (lastDraw) drawVotePanel(...lastDraw);
  });
}

// Shows `view` (null hides the panel); a press on a city calls onPick(choice, event). While the touch controls show (web/touch.js) the
// panel is placed among them (placeAmongControls); index.html places it otherwise
export function drawVotePanel(doc, view, onPick) {
  const $ = (id) => doc.getElementById(id);
  const panel = $('vote');
  panel.hidden = !view;
  lastDraw = [doc, view, onPick];
  if (!view) {
    drawnVote = '';
    listOpen = false;
    if ($('voteOpen')) $('voteOpen').hidden = true;
    return;
  }
  wireVoteOpen(doc);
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
      b.addEventListener('click', (e) => {
        lastDraw[2](c, e);
        if (!listOpen) return;
        listOpen = false;   // a vote folds the cities away again
        drawVotePanel(...lastDraw);
      });
      return b;
    }));
  }
  if (touch) placeAmongControls(doc, panel, overlay);
  else {
    panel.classList.remove('compact', 'strip', 'button', 'open');
    panel.removeAttribute('style');
    $('voteOpen').hidden = true;
  }
}
