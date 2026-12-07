// ABOUTME: Draws the world fight's vote on the next city over the game (index.html #vote): the line and one button per city with its
// ABOUTME: votes and the key that votes for it. front.js feeds it the view (world.js voteView) and sends the vote a press picks.
import { voteLine } from './world.js';

const SHOULDERS_BOTTOM = 1.25;   // the lower edge of the shoulder buttons, in touch units from the top (touch.js LAYOUT l1/r1: y 0.75, h 1.0)
let drawnVote = '';   // what the panel's buttons show now: they are rebuilt only when it changes, so a press and the focus are not lost each second

// Shows `view` (null hides the panel); a press on a city calls onPick(choice, event). While the touch controls show (web/touch.js) the
// panel sits under the shoulder buttons on the face buttons' side, its top in the controls' own unit; index.html places it otherwise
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
  panel.classList.toggle('mirror', touch && !!overlay.settings?.mirror);
  panel.style.top = touch ? `${SHOULDERS_BOTTOM * overlay.u + 4}px` : '';
  $('voteLine').textContent = voteLine(view, { touch });
  const key = JSON.stringify(view.choices);
  if (key === drawnVote) return;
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
