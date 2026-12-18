#!/usr/bin/env node
// Tests `inv active` / `inv clear`: activate an archive, report it, clear it.
//
// Builds a throwaway archive in a temp folder (no network, no build needed
// beyond dist/inv.exe) and checks the status text and exit codes.
//
//   node tests/active.js
'use strict';
const fs = require('fs');
const os = require('os');
const path = require('path');
const { spawn } = require('child_process');

const ROOT = path.resolve(__dirname, '..');
const INV = path.join(ROOT, 'dist', 'inv.exe');
if (!fs.existsSync(INV)) { console.error('FAIL: ' + INV + ' missing (build first)'); process.exit(2); }

const appdata = fs.mkdtempSync(path.join(os.tmpdir(), 'inv-active-'));
const arch = fs.mkdtempSync(path.join(os.tmpdir(), 'inv-active-arch-'));
const finish = (code, msg) => {
  try { fs.rmSync(appdata, { recursive: true, force: true }); } catch (e) {}
  try { fs.rmSync(arch, { recursive: true, force: true }); } catch (e) {}
  console.log(msg);
  process.exit(code);
};
const run = (args, cwd) => new Promise((resolve) => {
  const c = spawn(INV, args, { cwd: cwd || arch, env: Object.assign({}, process.env, { APPDATA: appdata }), windowsHide: true });
  let out = '';
  c.stdout.on('data', (d) => { out += d.toString(); });
  c.stderr.on('data', (d) => { out += d.toString(); });
  c.on('exit', (code) => resolve({ code, out }));
});

(async () => {
  const none = await run(['active']);
  if (none.code !== 1 || !/No active environment|not activated/i.test(none.out))
    return finish(1, 'FAIL: bare active before any activation (exit ' + none.code + '): ' + none.out);

  const init = await run(['init']);
  if (init.code !== 0) return finish(1, 'FAIL: inv init (exit ' + init.code + '): ' + init.out);

  fs.writeFileSync(path.join(arch, 'a.txt'), 'hello\n');
  const reg = await run(['reg', '.']);
  if (reg.code !== 0) return finish(1, 'FAIL: inv reg (exit ' + reg.code + '): ' + reg.out);

  const set = await run(['active', arch]);
  if (set.code !== 0 || !/Activated/.test(set.out))
    return finish(1, 'FAIL: inv active <dir> (exit ' + set.code + '): ' + set.out);

  const show = await run(['active']);
  if (show.code !== 0 || !/Active environment:/.test(show.out) || !show.out.includes(arch.split(path.sep).pop()))
    return finish(1, 'FAIL: inv active did not report the environment: ' + show.out);

  const clr = await run(['clear']);
  if (clr.code !== 0) return finish(1, 'FAIL: inv clear (exit ' + clr.code + '): ' + clr.out);

  const after = await run(['active']);
  if (after.code !== 1 || !/No active environment|not activated/i.test(after.out))
    return finish(1, 'FAIL: active after clear (exit ' + after.code + '): ' + after.out);

  finish(0, 'PASS: inv active activates an archive and inv clear forgets it');
})();

setTimeout(() => finish(1, 'FAIL: timed out'), 30000);
