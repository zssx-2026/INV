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
  const reset = await run(['clear']);
  if (reset.code !== 0) return finish(1, 'FAIL: inv clear (exit ' + reset.code + '): ' + reset.out);

  const none = await run(['active']);
  if (none.code !== 1 || !/No active environment|not activated/i.test(none.out))
    return finish(1, 'FAIL: bare active with nothing bound (exit ' + none.code + '): ' + none.out);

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

  const pr = await run(['prompt']);
  if (pr.code !== 0 || pr.out.trim() !== '[' + path.basename(arch) + ']')
    return finish(1, 'FAIL: inv prompt prefix: ' + JSON.stringify(pr.out));

  const initPs = await run(['shell-init', 'powershell']);
  if (initPs.code !== 0 || !/function global:prompt/.test(initPs.out) || !/inv prompt/.test(initPs.out))
    return finish(1, 'FAIL: shell-init powershell: ' + initPs.out);

  const initSh = await run(['shell-init', 'bash']);
  if (initSh.code !== 0 || !/PROMPT_COMMAND/.test(initSh.out) || !/inv prompt/.test(initSh.out))
    return finish(1, 'FAIL: shell-init bash: ' + initSh.out);

  const badOpt = await run(['active', '-bogus']);
  if (badOpt.code === 0 || !/Unknown option|不支持选项/.test(badOpt.out))
    return finish(1, 'FAIL: unknown option accepted: ' + badOpt.out);

  const extra = await run(['active', arch, 'oops']);
  if (extra.code === 0 || !/Too many arguments/.test(extra.out))
    return finish(1, 'FAIL: extra positional accepted: ' + extra.out);

  const typo = await run(['aktive']);
  if (typo.code === 0 || !/Did you mean|你可能想用/.test(typo.out) || !/active/.test(typo.out))
    return finish(1, 'FAIL: unknown command did not suggest: ' + typo.out);

  const clr = await run(['clear']);
  if (clr.code !== 0) return finish(1, 'FAIL: inv clear (exit ' + clr.code + '): ' + clr.out);

  const after = await run(['active']);
  if (after.code !== 1 || !/No active environment|not activated/i.test(after.out))
    return finish(1, 'FAIL: active after clear (exit ' + after.code + '): ' + after.out);

  const pr2 = await run(['prompt']);
  if (pr2.code !== 0 || pr2.out.trim() !== '')
    return finish(1, 'FAIL: prompt should be empty after clear: ' + JSON.stringify(pr2.out));

  finish(0, 'PASS: inv active/prompt/shell-init/clear behave');
})();

setTimeout(() => finish(1, 'FAIL: timed out'), 30000);
