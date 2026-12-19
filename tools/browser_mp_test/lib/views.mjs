// ABOUTME: Runs a check's views (a Mac and an iPhone, a phone and a computer...) one after the other into one result table: a view that
// ABOUTME: throws keeps the rows it had and gets a failed row, and the next view still runs, so the table always prints.

// `run(view, check)` checks one view; check(name, ok, detail) adds the row "[view] name". Returns [{name, ok, detail}] in order
export async function runViews(views, run) {
  const rows = [];
  for (const view of views) {
    const check = (name, ok, detail = '') => rows.push({ name: `[${view}] ${name}`, ok, detail: String(detail) });
    try {
      await run(view, check);
    } catch (e) {
      check('the view ran to the end', false, String(e?.message ?? e).split('\n')[0]);
    }
  }
  return rows;
}
