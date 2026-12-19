#!/usr/bin/env node
// Tests the JSON surfaces scripts use: `inv log -json` (history with tags) and
// `inv diff -json` (the change set).
//
//   node tests/json.js
'use strict';
const fs = require('fs');
const os = require('os');
const path = require('path');
const { spawn } = require('child_process');

const ROOT = path.resolve(__dirname, '..');
const INV = path.join(ROOT, 'dist', 'inv.exe');
if (!fs.existsSync(INV)) { console.error('FAIL: ' + INV + ' missing (build first)'); process.exit(2); }

const appdata = fs.mkdtempSync(path.join(os.tmpdir(), 'inv-json-'));
const arch = fs.mkdtempSync(path.join(os.tmpdir(), 'inv-json-arch-'));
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

(async () => {
  if ((await run(['clear'])).code !== 0) return finish(1, 'FAIL: inv clear');
  if ((await run(['init'])).code !== 0) return finish(1, 'FAIL: inv init');
  fs.writeFileSync(path.join(arch, 'a.txt'), 'one\n');
  if ((await run(['reg', '.'])).code !== 0) return finish(1, 'FAIL: inv reg');
  if ((await run(['tag', 'v1'])).code !== 0) return finish(1, 'FAIL: inv tag v1');
  fs.appendFileSync(path.join(arch, 'a.txt'), 'more\n');
  if ((await run(['snapshot', '-m', 'second one'])).code !== 0) return finish(1, 'FAIL: snapshot');

  const log = await run(['log', '-json']);
  if (log.code !== 0) return finish(1, 'FAIL: log -json exit ' + log.code);
  let hist;
  try { hist = JSON.parse(log.out); } catch (e) { return finish(1, 'FAIL: log -json not JSON: ' + log.out.slice(0, 200)); }
  if (!Array.isArray(hist) || hist.length < 2) return finish(1, 'FAIL: log -json should list snapshots');
  const first = hist[hist.length - 1];
  if (first.seq !== 1 || typeof first.id !== 'string' || first.files < 1)
    return finish(1, 'FAIL: log -json entry shape: ' + JSON.stringify(first));
  if (!Array.isArray(first.tags) || !first.tags.includes('v1'))
    return finish(1, 'FAIL: log -json lost the tag');
  if (!/second one/.test(JSON.stringify(hist))) return finish(1, 'FAIL: log -json lost a message');

  const clean = await run(['diff', '-json']);
  if (clean.code !== 0) return finish(1, 'FAIL: diff -json exit');
  let d0;
  try { d0 = JSON.parse(clean.out); } catch (e) { return finish(1, 'FAIL: diff -json not JSON'); }
  if (!Array.isArray(d0.changes) || d0.changes.length !== 0)
    return finish(1, 'FAIL: clean tree should have no changes: ' + clean.out.slice(0, 200));

  fs.appendFileSync(path.join(arch, 'a.txt'), 'two\n');
  fs.writeFileSync(path.join(arch, 'new.txt'), 'new\n');
  fs.writeFileSync(path.join(arch, 'gone.txt'), 'bye' + String.fromCharCode(10));

  const dirty = await run(['diff', '-json']);
  const d = JSON.parse(dirty.out);
  const byStatus = (st) => d.changes.filter((c) => c.status === st).map((c) => c.path);
  if (!byStatus('M').includes('a.txt')) return finish(1, 'FAIL: diff -json missed the modification');
  if (!byStatus('A').includes('new.txt')) return finish(1, 'FAIL: diff -json missed the addition');
  for (const c of d.changes) {
    if (typeof c.path !== 'string' || typeof c.status !== 'string')
      return finish(1, 'FAIL: diff -json change shape: ' + JSON.stringify(c));
  }
  if (d.archive !== path.basename(arch)) return finish(1, 'FAIL: diff -json archive name: ' + d.archive);

  const bad = await run(['log', '-json', '-n', '1']);
  const one = JSON.parse(bad.out);
  if (!Array.isArray(one) || one.length !== 1) return finish(1, 'FAIL: log -json ignored -n');

  finish(0, 'PASS: inv log -json and inv diff -json behave');
})();

setTimeout(() => finish(1, 'FAIL: timed out'), 90000);
