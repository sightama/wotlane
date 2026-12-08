// ABOUTME: The front panel's name box: the rule for names, and what happens when an online button is pressed with no name (the box is
// ABOUTME: marked, brought into view and focused, so a phone player whose message line is off-screen still sees what is missing).

// names travel in lobby lines: letters, digits, - and _ (the server's cleanName), up to 16
export const cleanName = (s) => s.replace(/[^A-Za-z0-9_-]/g, '').slice(0, 16);

// `box` is the name <input>, `say` writes the front panel's message line
export function askForName(box, say) {
  say('Type a name first (letters, digits, - and _).');
  box.setAttribute('aria-invalid', 'true');
  box.scrollIntoView({ block: 'center' });
  box.focus({ preventScroll: true });
}

// the mark goes as soon as the box holds a name
export function watchName(box) {
  box.addEventListener('input', () => { if (cleanName(box.value)) box.removeAttribute('aria-invalid'); });
}
