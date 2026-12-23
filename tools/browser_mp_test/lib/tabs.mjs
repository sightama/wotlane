// ABOUTME: Which browser each tab of latency.mjs opens in: the main one (--browser), Playwright's Firefox for the last --firefox tabs, and a
// ABOUTME: headless Playwright Chromium drawing with software GL (a slow device) for the --software-gl tabs before them.

const count = (name, n) => {
  if (!Number.isInteger(n) || n < 0) throw new Error(`${name}: a whole number of tabs, 0 or more (got ${n})`);
  return n;
};

// one of 'main', 'software-gl' or 'firefox' per tab, in order; throws when the counts do not fit the players
export function tabBrowsers({ players, firefox = 0, softwareGl = 0 }) {
  const ff = count('--firefox', firefox), soft = count('--software-gl', softwareGl);
  if (ff + soft > players) throw new Error(`--firefox and --software-gl: ${ff + soft} tabs of ${players}`);
  return Array.from({ length: players }, (_, i) => (i >= players - ff ? 'firefox' : i >= players - ff - soft ? 'software-gl' : 'main'));
}

// the browsers to launch for those tabs, each once, in the order 'main', 'software-gl', 'firefox': none that no tab uses
export function browsersToLaunch(tabs) {
  return ['main', 'software-gl', 'firefox'].filter((kind) => tabs.includes(kind));
}
