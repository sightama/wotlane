// ABOUTME: Draws the world fight's vote on the next city over the game (index.html #vote): the line and one button per city with its
// ABOUTME: votes and the key that votes for it, placed among the touch controls where it covers none. front.js feeds it the view.
import { micSpot, spotRect, talkSpot } from './voice_keys.js';
import { voteLine } from './world.js';

const GAP = 4;   // pixels kept between the panel and a control
const EDGE = 8;   // pixels kept between the panel and a side of the screen
let drawnVote = '';   // what the panel's buttons show now: they are rebuilt only when it changes, so a press and the focus are not lost each second

// The first place for a w x h box, at one of the lefts `xs` (tried in order, each from the top of the screen down), that keeps GAP from
// every rectangle in `taken` and stays on the screen: { left, top }, or null when there is none
export function freeSpot(vw, vh, taken, w, h, xs) {
  for (const left of xs) {
    for (let top = GAP; top + h <= vh - GAP; top += 2) {
      const r = { left, top, right: left + w, bottom: top + h };
      if (!taken.some((t) => r.left < t.right + GAP && t.left < r.right + GAP && r.top < t.bottom + GAP && t.top < r.bottom + GAP)) return { left, top };
    }
  }
  return null;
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

// On the touch controls: a three column grid in a side third of the screen, the face buttons' side first; if it fits nowhere, the same
// with shorter buttons; then one row centred (it may cross the middle); and, with no free place at all, that row at the top edge
function placeAmongControls(doc, panel, overlay) {
  const vw = doc.defaultView.innerWidth, vh = doc.defaultView.innerHeight;
  const taken = takenRects(doc, overlay);
  const third = vw / 3 - 2 * EDGE;
  const sides = overlay.settings?.mirror ? [EDGE, vw - EDGE - third] : [vw - EDGE - third, EDGE];
  const put = (left, top) => Object.assign(panel.style, { left: `${left}px`, top: `${top}px` });
  for (const layout of ['grid', 'compact']) {
    panel.classList.toggle('compact', layout === 'compact');
    panel.classList.remove('strip');
    panel.style.width = `${third}px`;
    const spot = freeSpot(vw, vh, taken, third, panel.offsetHeight, sides);
    if (spot) return put(spot.left, spot.top);
  }
  panel.classList.add('strip');
  panel.style.width = '';
  const w = panel.offsetWidth, h = panel.offsetHeight;
  const spot = freeSpot(vw, vh, taken, w, h, [(vw - w) / 2, EDGE, vw - EDGE - w]);
  put(spot?.left ?? (vw - w) / 2, spot?.top ?? GAP);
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
