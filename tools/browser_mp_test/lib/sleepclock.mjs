// ABOUTME: Tells a stalled page from a machine that slept: wall-clock time (Date.now) keeps going while the Mac sleeps, the monotonic
// ABOUTME: clock (process.hrtime, mach_absolute_time on macOS) does not. Used by the harnesses that time a boot or a fight.

// A stopwatch: slept() is how many milliseconds of wall-clock time passed without the monotonic clock since it started (0 awake, give or
// take a few ms)
export function sleepWatch() {
  const wall0 = Date.now(), mono0 = process.hrtime.bigint();
  return { slept: () => Date.now() - wall0 - Number(process.hrtime.bigint() - mono0) / 1e6 };
}

// The note a harness adds to a timeout: why the page made no progress, when the machine slept meanwhile
export function sleptNote(watch) {
  const ms = watch.slept();
  return ms > 5000 ? ` (the machine slept ${(ms / 1000).toFixed(0)} s meanwhile: not the page's stall)` : '';
}
