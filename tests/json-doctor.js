#!/usr/bin/env node
// Tests the JSON diagnostics: `inv tag -json` and `inv doctor -json`.
//
//   node tests/json-doctor.js
'use strict';
const fs = require('fs');
const os = require('os');
const path = require('path');
const { spawn } = require('child_process');

const ROOT = path.resolve(__dirname, '..');
const INV = path.join(ROOT, 'dist', 'inv.exe');
if (!fs.existsSync(INV)) { console.error('FAIL: ' + INV + ' missing (build first)'); process.exit(2); }

const appdata = fs.mkdtempSync(path.join(os.tmpdir(), 'inv-doc-'));
const arch = fs.mkdtempSync(path.join(os.tmpdir(), 'inv-doc-arch-'));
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

  const tags = await run(['tag', '-json']);
  if (tags.code !== 0) return finish(1, 'FAIL: tag -json exit');
  let list;
  try { list = JSON.parse(tags.out); } catch (e) { return finish(1, 'FAIL: tag -json not JSON: ' + tags.out.slice(0, 160)); }
  if (!Array.isArray(list) || list.length !== 1) return finish(1, 'FAIL: tag -json should list one tag');
  const t = list[0];
  if (t.name !== 'v1' || t.seq !== 1 || typeof t.id !== 'string' || typeof t.branch !== 'string')
    return finish(1, 'FAIL: tag -json entry shape: ' + JSON.stringify(t));

  const doctor = await run(['doctor', '-json']);
  if (doctor.code !== 0) return finish(1, 'FAIL: doctor -json exit');
  let doc;
  try { doc = JSON.parse(doctor.out); } catch (e) { return finish(1, 'FAIL: doctor -json not JSON: ' + doctor.out.slice(0, 160)); }
  for (const key of ['cwd', 'home', 'data', 'cache', 'free_disk', 'lang', 'self_tests', 'commands', 'errors', 'transport']) {
    if (!(key in doc)) return finish(1, 'FAIL: doctor -json missing ' + key);
  }
  if (doc.self_tests !== 20000) return finish(1, 'FAIL: doctor -json self_tests = ' + doc.self_tests);
  if (doc.commands < 40) return finish(1, 'FAIL: doctor -json commands = ' + doc.commands);
  if (!Array.isArray(doc.sign_in)) return finish(1, 'FAIL: doctor -json sign_in should be an array');

  finish(0, 'PASS: inv tag -json and inv doctor -json behave');
})();

setTimeout(() => finish(1, 'FAIL: timed out'), 60000);
