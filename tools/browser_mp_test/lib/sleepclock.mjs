// ABOUTME: Tells a stalled page from a machine that slept: a sleeping Mac freezes every process, so a 1 s timer in the harness misses
// ABOUTME: its ticks, and a gap of more than 10 s between two ticks is time slept. Used by the harnesses that time a boot or a fight.

// A gap between ticks longer than this is sleep; a busy machine delays a tick by a few seconds at most
const kSleepGapMs = 10000;

// The time slept since `start`, from the ticks of a timer (`tick(now)`, wall-clock ms): the gaps over kSleepGapMs, the one still open
// at `slept(now)` included
export class SleepGaps {
  constructor(start) {
    this.last = start;
    this.closed = 0;
  }

  tick(now) {
    if (now - this.last > kSleepGapMs) this.closed += now - this.last;
    this.last = now;
  }

  slept(now) {
    return this.closed + (now - this.last > kSleepGapMs ? now - this.last : 0);
  }
}

// A stopwatch of the time slept from now on: slept() in ms; stop() ends its timer (which never keeps the process alive) and freezes
// the count where it stands
export function sleepWatch() {
  const gaps = new SleepGaps(Date.now());
  const timer = setInterval(() => gaps.tick(Date.now()), 1000);
  timer.unref();
  let end = null;
  return {
    slept: () => gaps.slept(end ?? Date.now()),
    stop: () => { clearInterval(timer); end ??= Date.now(); },
  };
}

// The note a harness adds to a timeout: why the page made no progress, when the machine slept meanwhile
export function sleptNote(watch) {
  const ms = watch.slept();
  return ms > 0 ? ` (the machine slept ${(ms / 1000).toFixed(0)} s meanwhile: not the page's stall)` : '';
}
