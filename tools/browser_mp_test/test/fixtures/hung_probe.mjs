// ABOUTME: A stand-in probe for test/ab_plan.test.mjs: starts a child of its own that never ends, writes both pids to the file given,
// ABOUTME: and never ends itself (a probe whose page hung), so runLimited's time limit must end the whole process group.
import { spawn } from 'node:child_process';
import { writeFileSync } from 'node:fs';

const child = spawn(process.execPath, ['-e', 'setInterval(() => {}, 1000)'], { stdio: 'ignore' });
writeFileSync(process.argv[2], `${process.pid} ${child.pid}\n`);
setInterval(() => {}, 1000);
