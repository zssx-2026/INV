#!/usr/bin/env node
// Tests `inv revert <@seq>`: undo the change one snapshot introduced.
//
//   node tests/revert.js
'use strict';
const fs = require('fs');
const os = require('os');
const path = require('path');
const { spawn } = require('child_process');

const ROOT = path.resolve(__dirname, '..');
const INV = path.join(ROOT, 'dist', 'inv.exe');
if (!fs.existsSync(INV)) { console.error('FAIL: ' + INV + ' missing (build first)'); process.exit(2); }

const appdata = fs.mkdtempSync(path.join(os.tmpdir(), 'inv-rv-'));
const arch = fs.mkdtempSync(path.join(os.tmpdir(), 'inv-rv-arch-'));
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
  if ((await run(['reg', '.'])).code !== 0) return finish(1, 'FAIL: reg @1');
  write('f.txt', 'a\nB\nc\n');
  if ((await run(['reg', '.'])).code !== 0) return finish(1, 'FAIL: reg @2');
  write('f.txt', 'a\nB\nc\nd\n');
  if ((await run(['reg', '.'])).code !== 0) return finish(1, 'FAIL: reg @3');

  const dry = await run(['revert', '@3', '-dry-run', '-json']);
  const dryDoc = json(dry.out);
  if (!dryDoc || dryDoc.written.join() !== 'f.txt' || dryDoc.seq !== 3)
    return finish(1, 'FAIL: revert -dry-run: ' + dry.out);
  if (read('f.txt') !== 'a\nB\nc\nd\n') return finish(1, 'FAIL: revert -dry-run wrote to disk');

  const first = await run(['revert', '@3']);
  if (first.code !== 0) return finish(1, 'FAIL: revert @3: ' + first.out);
  if (read('f.txt') !== 'a\nB\nc\n') return finish(1, 'FAIL: revert @3 left ' + JSON.stringify(read('f.txt')));

  const second = await run(['revert', '@2']);
  if (second.code !== 0) return finish(1, 'FAIL: revert @2: ' + second.out);
  if (read('f.txt') !== 'a\nb\nc\n') return finish(1, 'FAIL: revert @2 left ' + JSON.stringify(read('f.txt')));

  const log = await run(['log', '-oneline']);
  if (!/revert .*@2/.test(log.out)) return finish(1, 'FAIL: revert did not commit: ' + log.out);

  const missing = await run(['revert', '@9']);
  if (missing.code === 0) return finish(1, 'FAIL: revert of a missing snapshot succeeded');

  const noSeq = await run(['revert']);
  if (noSeq.code === 0) return finish(1, 'FAIL: revert without a snapshot succeeded');

  return finish(0, 'REVERT_RESULT=PASS');
})().catch((e) => finish(1, 'FAIL: ' + (e && e.stack ? e.stack : e)));
