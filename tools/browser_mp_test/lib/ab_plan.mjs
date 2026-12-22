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
// plays), or gaming_mode.sh running (the orchestrator keeps the Mac light for a game). A command that only names them is not them
const GUARDS = [
  [/\.app\/Contents\/MacOS\/TFTClient/, 'the Teamfight Tactics client is running (Lane plays)'],
  [/^(\S*\/)?(ba|z)?sh\s+(\S*\/)?gaming_mode\.sh(\s|$)|^(\S*\/)?gaming_mode\.sh(\s|$)/, 'gaming_mode.sh is running (the Mac is kept light for a game)'],
];
export function guardReasons(commands) {
  return GUARDS.filter(([re]) => commands.some((c) => re.test(c))).map(([, why]) => why);
}
