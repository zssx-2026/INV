#!/usr/bin/env node
// Tests `inv tag` (list/create/move/delete), `inv log -tags` and
// `inv export -tar` (a real tar that a system extractor reads).
//
// Throwaway archive in a temp folder: no network, no build needed beyond
// dist/inv.exe.
//
//   node tests/tag-tar.js
'use strict';
const fs = require('fs');
const os = require('os');
const path = require('path');
const { spawn } = require('child_process');

const ROOT = path.resolve(__dirname, '..');
const INV = path.join(ROOT, 'dist', 'inv.exe');
if (!fs.existsSync(INV)) { console.error('FAIL: ' + INV + ' missing (build first)'); process.exit(2); }

const appdata = fs.mkdtempSync(path.join(os.tmpdir(), 'inv-tag-'));
const arch = fs.mkdtempSync(path.join(os.tmpdir(), 'inv-tag-arch-'));
const out = path.join(os.tmpdir(), 'inv-tag-' + process.pid);
const finish = (code, msg) => {
  for (const p of [appdata, arch, out]) {
    try { fs.rmSync(p, { recursive: true, force: true }); } catch (e) {}
  }
  console.log(msg);
  process.exit(code);
};
const run = (args, cwd) => new Promise((resolve) => {
  const c = spawn(INV, args, {
    cwd: cwd || arch,
    env: Object.assign({}, process.env, { APPDATA: appdata, INV_TOKEN: '' }),
    windowsHide: true,
  });
  let outText = '';
  c.stdout.on('data', (d) => { outText += d.toString(); });
  c.stderr.on('data', (d) => { outText += d.toString(); });
  c.on('exit', (code) => resolve({ code, out: outText }));
});

// Reads a named member out of an uncompressed ustar file.
const tarMember = (tar, name) => {
  const buf = fs.readFileSync(tar);
  for (let off = 0; off + 512 <= buf.length;) {
    const header = buf.subarray(off, off + 512);
    if (header.every((b) => b === 0)) return null;
    const rawName = header.subarray(0, 100).toString('utf8').replace(/\0.*$/, '');
    const prefix = header.subarray(345, 500).toString('utf8').replace(/\0.*$/, '');
    const full = prefix ? prefix + '/' + rawName : rawName;
    const size = parseInt(header.subarray(124, 136).toString('utf8').replace(/\0.*$/, '').trim() || '0', 8);
    if (full === name) return buf.subarray(off + 512, off + 512 + size).toString('utf8');
    off += 512 + Math.ceil(size / 512) * 512;
  }
  return null;
};

(async () => {
  const clear = await run(['clear']);
  if (clear.code !== 0) return finish(1, 'FAIL: inv clear: ' + clear.out);
  const init = await run(['init']);
  if (init.code !== 0) return finish(1, 'FAIL: inv init: ' + init.out);

  fs.writeFileSync(path.join(arch, 'a.txt'), 'first\n');
  fs.mkdirSync(path.join(arch, 'sub'));
  fs.writeFileSync(path.join(arch, 'sub', 'b.txt'), 'beta\n');
  if ((await run(['reg', '.'])).code !== 0) return finish(1, 'FAIL: inv reg');
  fs.writeFileSync(path.join(arch, 'a.txt'), 'second\n');
  if ((await run(['reg', '.'])).code !== 0) return finish(1, 'FAIL: second inv reg');

  // --- tag ---------------------------------------------------------------
  const empty = await run(['tag']);
  if (empty.code !== 0 || !/No tags on/.test(empty.out))
    return finish(1, 'FAIL: tag on an untagged branch: ' + empty.out);

  const create = await run(['tag', 'v1', '@1']);
  if (create.code !== 0 || !/Tagged v1 at .*@1/.test(create.out))
    return finish(1, 'FAIL: tag v1 @1: ' + create.out);

  const head = await run(['tag', 'latest']);
  if (head.code !== 0 || !/Tagged latest at .*@2/.test(head.out))
    return finish(1, 'FAIL: tag of the branch head: ' + head.out);

  const list = await run(['tag']);
  if (list.code !== 0 || !/^v1\s+\S+@1/m.test(list.out) || !/^latest\s+\S+@2/m.test(list.out))
    return finish(1, 'FAIL: tag list: ' + list.out);

  const conflict = await run(['tag', 'v1', '@2']);
  if (conflict.code === 0 || !/already points at/.test(conflict.out))
    return finish(1, 'FAIL: moving a tag without -force succeeded: ' + conflict.out);

  const moved = await run(['tag', 'v1', '@2', '-force']);
  if (moved.code !== 0 || !/Tagged v1 at .*@2/.test(moved.out))
    return finish(1, 'FAIL: tag -force move: ' + moved.out);

  const missing = await run(['tag', 'v1', '@99']);
  if (missing.code === 0) return finish(1, 'FAIL: tag of a missing snapshot succeeded');

  const logged = await run(['log', '-oneline', '-tags']);
  if (logged.code !== 0 || !/@2 .*\[latest\] \[v1\]/.test(logged.out) || /@1 .*\[/.test(logged.out))
    return finish(1, 'FAIL: log -tags: ' + logged.out);

  const drop = await run(['tag', '-d', 'v1']);
  if (drop.code !== 0 || !/Deleted tag v1/.test(drop.out))
    return finish(1, 'FAIL: tag -d: ' + drop.out);
  const dropMissing = await run(['tag', '-d', 'v1']);
  if (dropMissing.code !== 1 || !/No tag named v1/.test(dropMissing.out))
    return finish(1, 'FAIL: tag -d of a missing tag: ' + dropMissing.out);

  // Tags survive a reopen: meta.json is the only place they live.
  const afterReopen = await run(['log', '-oneline', '-tags']);
  if (!/@2 .*\[latest\]/.test(afterReopen.out) || /\[v1\]/.test(afterReopen.out))
    return finish(1, 'FAIL: tags did not persist: ' + afterReopen.out);

  // --- export -tar -------------------------------------------------------
  const tarPath = out + '.tar';
  const exp = await run(['export', '@1', tarPath, '-tar']);
  if (exp.code !== 0) return finish(1, 'FAIL: export -tar: ' + exp.out);
  if (!fs.existsSync(tarPath)) return finish(1, 'FAIL: export -tar wrote no file');
  const body = tarMember(tarPath, 'a.txt');
  if (body !== 'first\n')
    return finish(1, 'FAIL: tar member a.txt = ' + JSON.stringify(body));
  const nested = tarMember(tarPath, 'sub/b.txt');
  if (nested !== 'beta\n')
    return finish(1, 'FAIL: tar member sub/b.txt = ' + JSON.stringify(nested));

  const again = await run(['export', '@1', tarPath, '-tar']);
  if (again.code === 0 || !/already has files/.test(again.out))
    return finish(1, 'FAIL: export -tar overwrote without -force: ' + again.out);
  const forced = await run(['export', '@2', tarPath, '-tar', '-force']);
  if (forced.code !== 0) return finish(1, 'FAIL: export -tar -force: ' + forced.out);
  if (tarMember(tarPath, 'a.txt') !== 'second\n')
    return finish(1, 'FAIL: export -tar -force wrote the wrong revision');

  const badOpt = await run(['tag', 'x', '-bogus']);
  if (badOpt.code === 0 || !/Unknown option|不支持选项/.test(badOpt.out))
    return finish(1, 'FAIL: tag accepted an unknown option: ' + badOpt.out);

  finish(0, 'PASS: inv tag / log -tags / export -tar behave');
})();

setTimeout(() => finish(1, 'FAIL: timed out'), 90000);
