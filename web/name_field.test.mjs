// ABOUTME: Tests for askForName: an online button pressed with no name points the player at the name box (message, marked, in view,
// ABOUTME: focused), and typing a name clears the mark. Run: node --test web/
import { test } from 'node:test';
import assert from 'node:assert/strict';
import { askForName, watchName } from './name_field.js';

// the parts of an <input> these use: attributes, focus, scrolling and input listeners
function nameBox() {
  const box = {
    attrs: {}, focused: null, scrolled: null, listeners: {}, value: '',
    setAttribute(k, v) { this.attrs[k] = String(v); },
    removeAttribute(k) { delete this.attrs[k]; },
    focus(opts) { this.focused = opts ?? {}; },
    scrollIntoView(opts) { this.scrolled = opts ?? {}; },
    addEventListener(type, fn) { (this.listeners[type] ??= []).push(fn); },
    type(text) { this.value = text; for (const fn of this.listeners.input ?? []) fn(); },
  };
  return box;
}

test('with no name the player is told, and the name box is marked, brought into view and focused', () => {
  const box = nameBox();
  const said = [];
  askForName(box, (t) => said.push(t));
  assert.deepEqual(said, ['Type a name first (letters, digits, - and _).']);
  assert.equal(box.attrs['aria-invalid'], 'true');
  assert.deepEqual(box.scrolled, { block: 'center' });
  assert.ok(box.focused, 'the name box has the focus');
});

test('typing a name takes the mark away; an empty box keeps it', () => {
  const box = nameBox();
  watchName(box);
  askForName(box, () => {});
  box.type('   ');
  assert.equal(box.attrs['aria-invalid'], 'true');
  box.type('Lane');
  assert.equal(box.attrs['aria-invalid'], undefined);
});
