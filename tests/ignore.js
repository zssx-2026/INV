#!/usr/bin/env node
// Tests `.invignore`: `inv ignore` add/list/delete, the rules status/add honor,
// "!" re-includes and the directory-pattern form.
//
// Throwaway archive in a temp folder: no network, no build needed beyond
// dist/inv.exe.
//
//   node tests/ignore.js
'use strict';
const fs = require('fs');
const os = require('os');
const path = require('path');
const { spawn } = require('child_process');

const ROOT = path.resolve(__dirname, '..');
const INV = path.join(ROOT, 'dist', 'inv.exe');
if (!fs.existsSync(INV)) { console.error('FAIL: ' + INV + ' missing (build first)'); process.exit(2); }

const appdata = fs.mkdtempSync(path.join(os.tmpdir(), 'inv-ignore-'));
const arch = fs.mkdtempSync(path.join(os.tmpdir(), 'inv-ignore-arch-'));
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

  fs.mkdirSync(path.join(arch, 'build'));
  fs.mkdirSync(path.join(arch, 'src'));
  fs.writeFileSync(path.join(arch, 'build', 'out.o'), 'obj\n');
  fs.writeFileSync(path.join(arch, 'src', 'a.c'), 'int a;\n');
  fs.writeFileSync(path.join(arch, 'keep.txt'), 'keep\n');

  const none = await run(['ignore']);
  if (none.code !== 0 || !/No ignore rules/.test(none.out))
    return finish(1, 'FAIL: ignore on an empty list: ' + none.out);

  if ((await run(['ignore', 'build'])).code !== 0) return finish(1, 'FAIL: add build rule');
  if ((await run(['ignore', '*.o'])).code !== 0) return finish(1, 'FAIL: add *.o rule');
  const dup = await run(['ignore', 'build']);
  if (dup.code !== 0 || !/already ignored/.test(dup.out))
    return finish(1, 'FAIL: duplicate rule: ' + dup.out);

  const list = await run(['ignore']);
  if (list.code !== 0 || !/^build$/m.test(list.out) || !/^\*\.o$/m.test(list.out))
    return finish(1, 'FAIL: ignore list: ' + list.out);

  const status = await run(['status', '-short']);
  if (status.code !== 0) return finish(1, 'FAIL: status: ' + status.out);
  if (/build|\.o$/.test(status.out))
    return finish(1, 'FAIL: ignored paths reported by status: ' + status.out);
  if (!/A {2}keep\.txt/.test(status.out) || !/A {2}src\/a\.c/.test(status.out))
    return finish(1, 'FAIL: status lost tracked files: ' + status.out);

  // add/reg must skip ignored paths too
  if ((await run(['reg', '.'])).code !== 0) return finish(1, 'FAIL: inv reg');
  const ls = await run(['list', '-branch', '/']);
  if (/build|\.o/.test(ls.out))
    return finish(1, 'FAIL: ignored paths were committed: ' + ls.out);
  const snapFiles = await run(['log', '-stat', '-oneline']);
  // keep.txt + src/a.c + the src folder: the ignored build tree is not in it.
  if (!/3 (items|个)/.test(snapFiles.out) || /\.o/.test(snapFiles.out))
    return finish(1, 'FAIL: snapshot did not hold just the tracked files: ' + snapFiles.out);

  // "!" re-includes a path again (a pruned ignored folder stays pruned, as in git)
  if ((await run(['ignore', '*.log'])).code !== 0) return finish(1, 'FAIL: add *.log rule');
  fs.writeFileSync(path.join(arch, 'trace.log'), 'log\n');
  const stIgnored = await run(['status', '-short']);
  if (/trace\.log/.test(stIgnored.out))
    return finish(1, 'FAIL: *.log was not ignored: ' + stIgnored.out);
  if ((await run(['ignore', '!trace.log'])).code !== 0) return finish(1, 'FAIL: add ! rule');
  const st2 = await run(['status', '-short']);
  if (!/trace\.log/.test(st2.out))
    return finish(1, 'FAIL: "!" did not re-include trace.log: ' + st2.out);

  const removed = await run(['ignore', '-d', '*.o']);
  if (removed.code !== 0 || !/No longer ignoring/.test(removed.out))
    return finish(1, 'FAIL: ignore -d: ' + removed.out);
  const missing = await run(['ignore', '-d', '*.o']);
  if (missing.code !== 1 || !/No rule matching/.test(missing.out))
    return finish(1, 'FAIL: ignore -d of a missing rule: ' + missing.out);

  const cleared = await run(['ignore', '-clear']);
  if (cleared.code !== 0) return finish(1, 'FAIL: ignore -clear');
  const emptied = await run(['ignore']);
  if (!/No ignore rules/.test(emptied.out))
    return finish(1, 'FAIL: ignore -clear left rules: ' + emptied.out);

  const badOpt = await run(['ignore', '-bogus']);
  if (badOpt.code === 0 || !/Unknown option|不支持选项/.test(badOpt.out))
    return finish(1, 'FAIL: ignore accepted an unknown option: ' + badOpt.out);

  finish(0, 'PASS: .invignore rules drive status/add/reg');
})();

setTimeout(() => finish(1, 'FAIL: timed out'), 60000);
