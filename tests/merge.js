#!/usr/bin/env node
// Tests `inv merge <branch>`: the fast-forward case, a clean three-way merge of
// different files, an overlapping line conflict, and -dry-run/-json.
//
// The tool keeps one working tree, so a "branch-only" change is simulated by
// committing it on the branch and then restoring the base file before the
// target branch commits its own work.
//
//   node tests/merge.js
'use strict';
const fs = require('fs');
const os = require('os');
const path = require('path');
const { spawn } = require('child_process');

const ROOT = path.resolve(__dirname, '..');
const INV = path.join(ROOT, 'dist', 'inv.exe');
if (!fs.existsSync(INV)) { console.error('FAIL: ' + INV + ' missing (build first)'); process.exit(2); }

const appdata = fs.mkdtempSync(path.join(os.tmpdir(), 'inv-merge-'));
const arch = fs.mkdtempSync(path.join(os.tmpdir(), 'inv-merge-arch-'));
const finish = (code, msg) => {
  for (const p of [appdata, arch]) {
    try { fs.rmSync(p, { recursive: true, force: true }); } catch (e) {}
  }
  console.log(msg);
  process.exit(code);
};
const run = (args) => new Promise((resolve) => {
  const c = spawn(INV, args, {
    cwd: arch,
    env: Object.assign({}, process.env, { APPDATA: appdata, INV_TOKEN: '' }),
    windowsHide: true,
  });
  let out = '';
  c.stdout.on('data', (d) => { out += d.toString(); });
  c.stderr.on('data', (d) => { out += d.toString(); });
  c.on('exit', (code) => resolve({ code, out }));
});
const write = (rel, text) => fs.writeFileSync(path.join(arch, rel), text);
const read = (rel) => fs.readFileSync(path.join(arch, rel), 'utf8');
const json = (text) => {
  const start = text.indexOf('{');
  const end = text.lastIndexOf('}');
  return start < 0 || end < 0 ? null : JSON.parse(text.slice(start, end + 1));
};
const reg = async (extra) => {
  const r = await run(['reg', '.'].concat(extra || []));
  if (r.code !== 0) finish(1, 'FAIL: inv reg ' + (extra || []).join(' ') + ': ' + r.out);
  return r;
};

(async () => {
  if ((await run(['clear'])).code !== 0) return finish(1, 'FAIL: inv clear');
  if ((await run(['init'])).code !== 0) return finish(1, 'FAIL: inv init');

  write('f.txt', 'a\nb\nc\n');
  write('keep.txt', 'solo\n');
  await reg();
  await reg(['-branch', '/branches/feat']);

  // Branch-only change, then the base file is restored before main commits.
  write('f.txt', 'A\nb\nc\n');
  await reg(['-branch', '/branches/feat']);
  write('f.txt', 'a\nb\nc\n');
  write('keep.txt', 'solo-main\n');
  await reg();

  const upToDate = await run(['merge', '/m7']);
  if (upToDate.code === 0) return finish(1, 'FAIL: merging a branch into itself should fail');

  const dry = await run(['merge', 'feat', '-dry-run', '-json']);
  const dryDoc = json(dry.out);
  if (!dryDoc || dryDoc.conflicts.length !== 0 || dryDoc.written.join() !== 'f.txt')
    return finish(1, 'FAIL: merge -dry-run -json: ' + dry.out);
  if (read('f.txt') !== 'a\nb\nc\n') return finish(1, 'FAIL: -dry-run wrote to the working tree');

  const clean = await run(['merge', 'feat', '-json']);
  const cleanDoc = json(clean.out);
  if (clean.code !== 0 || !cleanDoc || cleanDoc.written.join() !== 'f.txt')
    return finish(1, 'FAIL: clean merge: ' + clean.out);
  if (read('f.txt') !== 'A\nb\nc\n') return finish(1, 'FAIL: merge did not take their version');
  if (read('keep.txt') !== 'solo-main\n') return finish(1, 'FAIL: merge clobbered our own change');

  // The clean merge committed, so a second merge has nothing to do.
  const again = await run(['merge', 'feat']);
  if (again.code !== 0 || !/Nothing to do|Already up to date/.test(again.out))
    return finish(1, 'FAIL: second merge: ' + again.out);

  // Overlapping change on the same line conflicts.
  write('f.txt', 'B\nb\nc\n');
  await reg(['-branch', '/branches/feat']);
  write('f.txt', 'C\nb\nc\n');
  await reg();
  const clash = await run(['merge', 'feat']);
  if (clash.code !== 1 || !/^C {2}f\.txt/m.test(clash.out))
    return finish(1, 'FAIL: conflicting merge should report the path and exit 1: ' + clash.out);
  const conflicted = read('f.txt');
  if (!conflicted.includes('<<<<<<<') || !conflicted.includes('=======') ||
      !conflicted.includes('>>>>>>>') || !conflicted.includes('C') || !conflicted.includes('B'))
    return finish(1, 'FAIL: conflict markers missing: ' + conflicted);

  // 2.1.0: the conflict leaves state that status reports and -continue/-abort clear.
  const during = await run(['status', '-json']);
  const duringDoc = json(during.out);
  if (!duringDoc || !duringDoc.merge || duringDoc.merge.conflicts.join() !== 'f.txt')
    return finish(1, 'FAIL: status does not report the merge: ' + during.out);
  if (!/Merging \/branches\/feat/.test((await run(['status'])).out))
    return finish(1, 'FAIL: status text does not mention the merge');

  const shortStatus = await run(['status', '-short']);
  if (!/Merging .branches.feat into/.test(shortStatus.out))
    return finish(1, 'FAIL: status -short does not mention the merge: ' + shortStatus.out);

  const stuck = await run(['merge', '-continue']);
  if (stuck.code === 0 || !/conflict markers/.test(stuck.out))
    return finish(1, 'FAIL: -continue with markers should refuse: ' + stuck.out);

  fs.writeFileSync(path.join(arch, 'f.txt'), 'RESOLVED\nb\nc\n');
  const continued = await run(['merge', '-continue', '-message', 'resolved by hand']);
  if (continued.code !== 0) return finish(1, 'FAIL: merge -continue: ' + continued.out);
  const afterContinue = await run(['log', '-oneline']);
  if (!/resolved by hand/.test(afterContinue.out))
    return finish(1, 'FAIL: -continue did not commit with the message: ' + afterContinue.out);
  if ((await run(['status', '-json'])).out.includes('"merge"'))
    return finish(1, 'FAIL: the merge state survived -continue');

  // -abort puts the target tree back and forgets the merge.
  write('f.txt', 'B\nb\nc\n');
  await reg(['-branch', '/branches/feat']);
  write('f.txt', 'D\nb\nc\n');
  await reg();
  const clash2 = await run(['merge', 'feat']);
  if (clash2.code !== 1) return finish(1, 'FAIL: second conflict did not happen');
  const aborted = await run(['merge', '-abort']);
  if (aborted.code !== 0 || read('f.txt') !== 'D\nb\nc\n')
    return finish(1, 'FAIL: merge -abort: ' + aborted.out);
  if ((await run(['status', '-json'])).out.includes('"merge"'))
    return finish(1, 'FAIL: -abort left the merge state behind');

  // 2.19.0: cross-branch diff compares this branch's head with another
  // branch's snapshot. feat still has f.txt = B..., main has D...
  const crossDiff = await run(['diff', '/branches/feat']);
  if (crossDiff.code !== 0 || !/^M {2}f\.txt/m.test(crossDiff.out))
    return finish(1, 'FAIL: diff /branches/feat: ' + crossDiff.out);
  const crossJson = await run(['diff', '/branches/feat', '-json']);
  const crossDoc = json(crossJson.out);
  if (!crossDoc || crossDoc.to_branch !== '/branches/feat' ||
      crossDoc.changes.length !== 1 || crossDoc.changes[0].path !== 'f.txt')
    return finish(1, 'FAIL: diff /branches/feat -json: ' + crossJson.out);
  const crossPatch = await run(['diff', '/branches/feat', '-p']);
  if (crossPatch.code !== 0 || !/--- a\/f\.txt/.test(crossPatch.out) ||
      !/^-D$/m.test(crossPatch.out) || !/^\+B$/m.test(crossPatch.out))
    return finish(1, 'FAIL: diff /branches/feat -p: ' + crossPatch.out);
  const crossSeq = await run(['diff', '/branches/feat', '@1']);
  if (crossSeq.code !== 0 || !crossSeq.out.includes('f.txt'))
    return finish(1, 'FAIL: diff /branches/feat @1: ' + crossSeq.out);

  const missing = await run(['merge', 'nope']);
  if (missing.code === 0) return finish(1, 'FAIL: merging a missing branch succeeded');

  const noArg = await run(['merge']);
  if (noArg.code === 0) return finish(1, 'FAIL: merge without a branch succeeded');

  return finish(0, 'MERGE_RESULT=PASS');
})().catch((e) => finish(1, 'FAIL: ' + (e && e.stack ? e.stack : e)));
