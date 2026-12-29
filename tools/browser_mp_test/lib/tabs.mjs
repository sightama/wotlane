// ABOUTME: Which browser each tab of latency.mjs opens in: the main one (--browser), Playwright's Firefox for the last --firefox tabs, and a
// ABOUTME: headless Playwright Chromium drawing with software GL (a slow device) for the --software-gl tabs before them.
import { drawsAsAsked } from './infra.mjs';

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

// whether a tab of kind `tab` draws as asked, given the WebGL renderer its page names: a main tab of --browser chromium-gpu on the
// graphics card; the software-GL and Firefox tabs draw however their browser does
export function tabDrawsAsAsked(tab, browser, renderer) {
  return drawsAsAsked(tab === 'main' ? browser : tab, renderer);
}

// the browsers to launch for those tabs, each once, in the order 'main', 'software-gl', 'firefox': none that no tab uses
export function browsersToLaunch(tabs) {
  return ['main', 'software-gl', 'firefox'].filter((kind) => tabs.includes(kind));
}
