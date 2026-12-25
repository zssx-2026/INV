#!/usr/bin/env node
// Tests `inv cherry-pick <@seq>`: one snapshot's change replayed onto the head,
// the -dry-run behaviour, the JSON shape and the error paths.
//
//   node tests/cherry-pick.js
'use strict';
const fs = require('fs');
const os = require('os');
const path = require('path');
const { spawn } = require('child_process');

const ROOT = path.resolve(__dirname, '..');
const INV = path.join(ROOT, 'dist', 'inv.exe');
if (!fs.existsSync(INV)) { console.error('FAIL: ' + INV + ' missing (build first)'); process.exit(2); }

const appdata = fs.mkdtempSync(path.join(os.tmpdir(), 'inv-cp-'));
const arch = fs.mkdtempSync(path.join(os.tmpdir(), 'inv-cp-arch-'));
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

(async () => {
  if ((await run(['clear'])).code !== 0) return finish(1, 'FAIL: inv clear');
  if ((await run(['init'])).code !== 0) return finish(1, 'FAIL: inv init');

  write('f.txt', 'a\nb\nc\n');
  write('g.txt', 'one\n');
  if ((await run(['reg', '.'])).code !== 0) return finish(1, 'FAIL: reg @1');

  // @2 changes both files, @3 reverts them, so @2's change can be replayed.
  write('f.txt', 'a\nB\nc\n');
  write('g.txt', 'two\n');
  if ((await run(['reg', '.'])).code !== 0) return finish(1, 'FAIL: reg @2');
  write('f.txt', 'a\nb\nc\n');
  write('g.txt', 'one\n');
  if ((await run(['reg', '.'])).code !== 0) return finish(1, 'FAIL: reg @3');

  const dry = await run(['cherry-pick', '@2', '-dry-run', '-json']);
  const dryDoc = json(dry.out);
  if (!dryDoc || dryDoc.written.sort().join() !== 'f.txt,g.txt' || dryDoc.seq !== 2)
    return finish(1, 'FAIL: cherry-pick -dry-run: ' + dry.out);
  if (read('f.txt') !== 'a\nb\nc\n') return finish(1, 'FAIL: -dry-run wrote to the disk');

  const picked = await run(['cherry-pick', '@2']);
  if (picked.code !== 0) return finish(1, 'FAIL: cherry-pick: ' + picked.out);
  if (read('f.txt') !== 'a\nB\nc\n' || read('g.txt') !== 'two\n')
    return finish(1, 'FAIL: cherry-pick wrote the wrong content');

  const log = await run(['log', '-oneline']);
  if (!/cherry-pick .*@2/.test(log.out))
    return finish(1, 'FAIL: cherry-pick did not commit: ' + log.out);

  const missing = await run(['cherry-pick', '@9']);
  if (missing.code === 0) return finish(1, 'FAIL: cherry-pick of a missing snapshot succeeded');

  const noSeq = await run(['cherry-pick']);
  if (noSeq.code === 0) return finish(1, 'FAIL: cherry-pick without a snapshot succeeded');

  return finish(0, 'CHERRY_PICK_RESULT=PASS');
})().catch((e) => finish(1, 'FAIL: ' + (e && e.stack ? e.stack : e)));
