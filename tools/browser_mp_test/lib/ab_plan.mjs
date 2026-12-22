// ABOUTME: The state-at-fight A/B's order of probe runs (state_at_fight_ab.mjs: arms alternating, browsers interleaved) and the
// ABOUTME: guards that refuse its start while Lane plays (the Teamfight Tactics client, the orchestrator's gaming_mode.sh).

// Each block runs both arms in each browser; the arm that goes first alternates from block to block (off-on, then on-off), so a drift
// of the machine over the session falls on both arms alike
export function abPlan({ browsers, blocks }) {
  const plan = [];
  for (let block = 1; block <= blocks; ++block)
    for (const browser of browsers)
      for (const arm of block % 2 ? ['off', 'on'] : ['on', 'off'])
        plan.push({ block, browser, arm });
  return plan;
}

// Why the A/B must not start, from the machine's process command lines (ps -axo command=): the Teamfight Tactics client running (Lane
// plays), or gaming_mode.sh running (the orchestrator keeps the Mac light for a game), its shell's flags or not. A command that only
// names them is not them. `commands` null (ps failed): the guards cannot be checked, so it refuses
const GUARDS = [
  [/\.app\/Contents\/MacOS\/TFTClient/, 'the Teamfight Tactics client is running (Lane plays)'],
  [/^(\S*\/)?(ba|z)?sh(\s+-\S+)*\s+(\S*\/)?gaming_mode\.sh(\s|$)|^(\S*\/)?gaming_mode\.sh(\s|$)/, 'gaming_mode.sh is running (the Mac is kept light for a game)'],
];
export function guardReasons(commands) {
  if (!commands) return ['could not list the processes (ps failed): the guards cannot be checked'];
  return GUARDS.filter(([re]) => commands.some((c) => re.test(c))).map(([, why]) => why);
}

// What one join_probe run gave, from its exit status and its results.json (null when there is none): its visits, and whether it is a
// whole run (exit 0 and as many visits as asked, real ones). A failed run's visits are marked probeFailed and each visit it did not give
// counts as a failed join, so the decision (lib/ab_stats.mjs decide) never takes it for a measurement. Made-up visits (a dry run's,
// left in the folder) are none
export function probeOutcome({ code, parsed, visitors }) {
  const rows = Array.isArray(parsed?.rows) && !parsed.made_up ? parsed.rows : [];
  const ok = code === 0 && rows.length === visitors;
  if (ok) return { rows, ok };
  const failed = rows.map((r) => ({ ...r, probeFailed: true }));
  for (let i = failed.length; i < visitors; ++i) failed.push({ marks: {}, errors: ['probe run failed'], gaps: {}, probeFailed: true });
  return { rows: failed, ok };
}
