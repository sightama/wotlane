// ABOUTME: The front page's Controls section: Keyboard and mouse, Controller and Touch tabs filled from the rows the input code is checked
// ABOUTME: against (web/controls.js, web/touch.js), opening on Touch on a phone. Loaded after those two; builds its tables when the page loads.
'use strict';

const HelpRows = typeof module !== 'undefined' && module.exports
  ? { ...require('./controls.js'), touchRows: require('./touch.js').touchRows }
  : { controlRows: globalThis.controlRows, padRows: globalThis.padRows, touchRows: globalThis.wotTouchRows, voiceRows: globalThis.voiceRows };

const VOICE_NOTE = 'Voice chat turns on as you join a lobby or the world and asks for your microphone (you can say no and still hear others). '
  + 'In a fight, the Voice button at the bottom left (VOICE on a phone) turns it on or off, picks push to talk or open mic, and hides it. '
  + 'The voice chat rows are the defaults: change them in Settings, Voice.';

// one tab per way to play: its column headings, its rows (the game's, then voice chat's) and what the table cannot show
function helpTabs() {
  const voice = HelpRows.voiceRows();
  return [
    { id: 'keys', label: 'Keyboard and mouse', head: ['Action', 'Keys'], rows: [...HelpRows.controlRows(), ...voice.keys], notes: [
      'Click the game once so the mouse turns the camera. Esc lets the mouse go.',
      'These are the default keys. Change them in Settings, Controls.',
      VOICE_NOTE,
    ] },
    { id: 'pad', label: 'Controller', head: ['Action', 'Xbox', 'PlayStation'], rows: [...HelpRows.padRows(), ...voice.pad.map(([does, how]) => [does, how, how])], notes: [
      'Connect a controller and press any button. It works on a computer and on a phone.',
      'Change the buttons in the game: main menu, Recompiled options, Controls.',
      'The table is for Lock-on Off (Settings, Game). Tap or Hold locks on with RB (R1) alone and moves block to LB (L1) and strafe to LT and RT (L2 and R2).',
      VOICE_NOTE,
    ] },
    { id: 'touch', label: 'Touch', head: ['Action', 'How'], rows: [...HelpRows.touchRows(), ...voice.touch], notes: [
      'Hold the phone sideways: the buttons show in landscape.',
      'The touch buttons step aside while a controller is connected.',
      VOICE_NOTE,
    ] },
  ];
}

// the tab to open: Touch on a screen with no mouse or trackpad (`matchMedia`: the window's)
const firstHelpTab = (matchMedia) => (matchMedia && !matchMedia('(any-pointer: fine)').matches ? 'touch' : 'keys');

// whether the section starts open: on a wide screen; on a phone its tables would push Settings and the rest of the card two screens down
const openAtStart = (matchMedia) => !!matchMedia?.('(min-width: 700px)').matches;

function fillHelpTable(document, table, tab) {
  const cell = (tag, text) => Object.assign(document.createElement(tag), { textContent: text });
  const head = document.createElement('tr');
  head.append(...tab.head.map((t) => cell('th', t)));
  const body = tab.rows.map((r) => {
    const tr = document.createElement('tr');
    tr.append(cell('th', r[0]), ...r.slice(1).map((t) => cell('td', t)));
    tr.firstChild.scope = 'row';
    return tr;
  });
  for (const th of head.children) th.scope = 'col';
  table.replaceChildren(document.createElement('thead'), document.createElement('tbody'));
  table.tHead.append(head);
  table.tBodies[0].append(...body);
}

// fills the section's tables and notes, wires the tabs (arrow keys move between them, Home and End go to the first and last) and opens the
// first one; the section shows once it is filled, open on a wide screen
function mountControlsHelp(document, matchMedia) {
  const tabs = helpTabs();
  const $ = (id) => document.getElementById(id);
  const show = (id) => {
    for (const t of tabs) {
      $('help-' + t.id).setAttribute('aria-selected', String(t.id === id));
      $('help-' + t.id).tabIndex = t.id === id ? 0 : -1;
      $('helpPanel-' + t.id).hidden = t.id !== id;
    }
  };
  for (const t of tabs) {
    fillHelpTable(document, $('helpPanel-' + t.id).querySelector('table'), t);
    $('helpPanel-' + t.id).querySelector('ul').replaceChildren(...t.notes.map((n) => Object.assign(document.createElement('li'), { textContent: n })));
    $('help-' + t.id).addEventListener('click', () => show(t.id));
  }
  $('helpTabs').addEventListener('keydown', (e) => {
    const at = tabs.findIndex((t) => $('help-' + t.id).getAttribute('aria-selected') === 'true');
    const to = { ArrowRight: at + 1, ArrowLeft: at - 1, Home: 0, End: tabs.length - 1 }[e.key];
    if (to === undefined) return;
    e.preventDefault();
    const next = tabs[(to + tabs.length) % tabs.length].id;
    show(next);
    $('help-' + next).focus();
  });
  show(firstHelpTab(matchMedia));
  $('helpFold').open = openAtStart(matchMedia);
  $('help').hidden = false;
}

if (typeof module !== 'undefined' && module.exports) module.exports = { helpTabs, firstHelpTab, openAtStart, mountControlsHelp };
else if (globalThis.document?.getElementById('help')) mountControlsHelp(globalThis.document, globalThis.matchMedia?.bind(globalThis));
