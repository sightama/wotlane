// ABOUTME: Options of the scripts that can play on a site (dropin_live.mjs, stream_live.mjs): --url is required, and an unknown option,
// ABOUTME: a missing value or the next option in a value's place is refused, so a typing mistake never lands on the live site.
import { parseArgs } from 'node:util';

const URL_HELP = '--url is required: the site to play on, --url https://playwotm.com/ for the live site (its public world, beside anyone ' +
  'in it) or --url "http://127.0.0.1:<port>/?server=ws://127.0.0.1:<ws port>" for a local page and server';

// argv without node and the script; options as node:util parseArgs takes them (url is added). { values } or { error }
export function liveOptions(argv, options) {
  let values;
  try {
    ({ values } = parseArgs({ args: argv, options: { ...options, url: { type: 'string' } }, strict: true, allowPositionals: false }));
  } catch (e) {
    return { error: e.message.split('\n')[0] };
  }
  if (!values.url) return { error: URL_HELP };
  try {
    new URL(values.url);
  } catch {
    return { error: `--url ${values.url} is not an address (${URL_HELP})` };
  }
  return { values: { ...values } };
}
