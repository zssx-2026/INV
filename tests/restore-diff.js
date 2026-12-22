#!/usr/bin/env node
// Tests the 1.8.0 snapshot services: `inv diff @a @b` (two snapshots instead of
// the working tree) and `inv restore <path> [@seq]` (write one file back from a
// snapshot).
//
// Throwaway archive in a temp folder: no network, no build beyond dist/inv.exe.
//
//   node tests/restore-diff.js
'use strict';
const fs = require('fs');
const os = require('os');
const path = require('path');
const { spawn } = require('child_process');

const ROOT = path.resolve(__dirname, '..');
const INV = path.join(ROOT, 'dist', 'inv.exe');
if (!fs.existsSync(INV)) { console.error('FAIL: ' + INV + ' missing (build first)'); process.exit(2); }

const appdata = fs.mkdtempSync(path.join(os.tmpdir(), 'inv-rd-'));
const arch = fs.mkdtempSync(path.join(os.tmpdir(), 'inv-rd-arch-'));
const finish = (code, msg) => {
  for (const p of [appdata, arch]) {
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
  let out = '';
  c.stdout.on('data', (d) => { out += d.toString(); });
  c.stderr.on('data', (d) => { out += d.toString(); });
  c.on('exit', (code) => resolve({ code, out }));
});
const write = (rel, text) => {
  const p = path.join(arch, rel);
  fs.mkdirSync(path.dirname(p), { recursive: true });
  fs.writeFileSync(p, text);
};
const read = (rel) => {
  try { return fs.readFileSync(path.join(arch, rel), 'utf8'); } catch (e) { return null; }
};
const json = (text) => {
  const start = text.indexOf('{');
  const end = text.lastIndexOf('}');
  return start < 0 || end < 0 ? null : JSON.parse(text.slice(start, end + 1));
};

(async () => {
  if ((await run(['clear'])).code !== 0) return finish(1, 'FAIL: inv clear');
  if ((await run(['init'])).code !== 0) return finish(1, 'FAIL: inv init');

  // @1: keep.txt + gone.txt
  write('keep.txt', 'keep v1\n');
  write('gone.txt', 'gone v1\n');
  if ((await run(['reg', '.'])).code !== 0) return finish(1, 'FAIL: reg @1');

  // @2: keep.txt changes, gone.txt disappears, fresh.txt appears
  write('keep.txt', 'keep v2\n');
  fs.rmSync(path.join(arch, 'gone.txt'));
  write('fresh.txt', 'fresh v2\n');
  if ((await run(['reg', '.'])).code !== 0) return finish(1, 'FAIL: reg @2');

  // --- diff @1 @2 --------------------------------------------------------
  const names = await run(['diff', '@1', '@2', '-name-only']);
  if (names.code !== 0) return finish(1, 'FAIL: diff @1 @2: ' + names.out);
  const listed = names.out.split(/\r?\n/).map((l) => l.trim()).filter(Boolean).sort();
  const expect = ['fresh.txt', 'gone.txt', 'keep.txt'];
  if (JSON.stringify(listed) !== JSON.stringify(expect))
    return finish(1, 'FAIL: diff @1 @2 -name-only listed ' + JSON.stringify(listed));

  const full = await run(['diff', '@1', '@2']);
  if (!/^A {2}fresh\.txt/m.test(full.out) || !/^M {2}keep\.txt/m.test(full.out) || !/^D {2}gone\.txt/m.test(full.out))
    return finish(1, 'FAIL: diff @1 @2 statuses: ' + full.out);

  const asJson = await run(['diff', '@1', '@2', '-json']);
  const parsed = json(asJson.out);
  if (!parsed || parsed.from !== 1 || parsed.to !== 2) return finish(1, 'FAIL: diff -json head: ' + asJson.out);
  const byPath = {};
  for (const c of parsed.changes) byPath[c.path] = c.status + (c.size ? ':' + c.size : '');
  if (byPath['fresh.txt'] !== 'A:9' || byPath['keep.txt'] !== 'M:8' || byPath['gone.txt'] !== 'D:8')
    return finish(1, 'FAIL: diff -json changes: ' + JSON.stringify(byPath));

  // Reversed: the same three paths, with A/D swapped.
  const reversed = await run(['diff', '@2', '@1', '-json']);
  const rev = json(reversed.out);
  const revStatus = {};
  for (const c of rev.changes) revStatus[c.path] = c.status;
  if (revStatus['fresh.txt'] !== 'D' || revStatus['gone.txt'] !== 'A' || revStatus['keep.txt'] !== 'M')
    return finish(1, 'FAIL: reversed diff: ' + JSON.stringify(revStatus));

  const same = await run(['diff', '@1', '@1']);
  if (same.code !== 0 || !/@1.*@1.*identical/i.test(same.out))
    return finish(1, 'FAIL: diff @1 @1: ' + same.out);

  const filtered = await run(['diff', '@1', '@2', '-path', 'keep*', '-name-only']);
  if (filtered.out.trim() !== 'keep.txt')
    return finish(1, 'FAIL: diff -path filter: ' + filtered.out);

  const missingSnap = await run(['diff', '@1', '@9']);
  if (missingSnap.code === 0 || !/@9/.test(missingSnap.out))
    return finish(1, 'FAIL: diff against a missing snapshot succeeded: ' + missingSnap.out);

  // --- restore -----------------------------------------------------------
  // Default seq is head: gone.txt is absent from @2, so restore must fail.
  const notInHead = await run(['restore', 'gone.txt']);
  if (notInHead.code === 0 || !/matches/.test(notInHead.out))
    return finish(1, 'FAIL: restore of a path missing from head succeeded: ' + notInHead.out);

  const back = await run(['restore', 'gone.txt', '@1']);
  if (back.code !== 0) return finish(1, 'FAIL: restore gone.txt @1: ' + back.out);
  if (read('gone.txt') !== 'gone v1\n')
    return finish(1, 'FAIL: restore wrote ' + JSON.stringify(read('gone.txt')));

  // Working tree now matches @1 for that path: diff against head shows D? no, M
  const afterRestore = await run(['diff', '-name-only']);
  if (!/gone\.txt/.test(afterRestore.out))
    return finish(1, 'FAIL: restored file did not show up in the working tree diff: ' + afterRestore.out);

  // Glob restore, with a dry run first: the file stays deleted until the real run.
  const dry = await run(['restore', 'k*.txt', '-dry-run']);
  if (dry.code !== 0 || !/dry run/i.test(dry.out)) return finish(1, 'FAIL: restore -dry-run: ' + dry.out);
  if (read('keep.txt') !== 'keep v2\n')
    return finish(1, 'FAIL: restore -dry-run touched the working tree: ' + JSON.stringify(read('keep.txt')));

  const glob = await run(['restore', 'k*.txt', '@1']);
  if (glob.code !== 0 || read('keep.txt') !== 'keep v1\n')
    return finish(1, 'FAIL: restore glob @1: ' + glob.out + ' -> ' + JSON.stringify(read('keep.txt')));

  // -json reports the byte count and the sequence it read.
  const restoreJson = await run(['restore', 'fresh.txt', '@2', '-json']);
  const rj = json(restoreJson.out);
  if (!rj || rj.seq !== 2 || rj.dry_run !== false || !Array.isArray(rj.files) || rj.files[0] !== 'fresh.txt')
    return finish(1, 'FAIL: restore -json: ' + restoreJson.out);

  // --- unified patch (-p) ------------------------------------------------
  const patch = await run(['diff', '@1', '@2', '-p']);
  if (patch.code !== 0) return finish(1, 'FAIL: diff -p: ' + patch.out);
  const patchText = patch.out.replace(/\r\n/g, '\n');
  if (!patchText.includes('--- a/keep.txt') || !patchText.includes('+++ b/keep.txt'))
    return finish(1, 'FAIL: diff -p headers: ' + patch.out);
  if (!/^@@ -\d+,\d+ \+\d+,\d+ @@$/m.test(patchText))
    return finish(1, 'FAIL: diff -p hunk header: ' + patch.out);
  if (!/^-keep v1$/m.test(patchText) || !/^\+keep v2$/m.test(patchText))
    return finish(1, 'FAIL: diff -p change lines: ' + patch.out);
  if (!/^\+fresh v2$/m.test(patchText)) return finish(1, 'FAIL: diff -p missing the added file: ' + patch.out);
  if (!/^-gone v1$/m.test(patchText)) return finish(1, 'FAIL: diff -p missing the deleted file: ' + patch.out);
  if (/-keep v1[\s\S]*?\+fresh v2/.test(patchText) === false && !/\+fresh v2[\s\S]*?-keep v1/.test(patchText))
    return finish(1, 'FAIL: diff -p emitted no multi-file patch: ' + patch.out);

  // The working-tree patch reads head for the old side and the disk for the new.
  fs.writeFileSync(path.join(arch, 'keep.txt'), 'keep v3\n');
  const treePatch = await run(['diff', '-p']);
  if (treePatch.code !== 0 || !/^-keep v2$/m.test(treePatch.out) || !/^\+keep v3$/m.test(treePatch.out))
    return finish(1, 'FAIL: diff -p on the working tree: ' + treePatch.out);

  // --- restore -all ------------------------------------------------------
  fs.rmSync(path.join(arch, 'keep.txt'));
  fs.rmSync(path.join(arch, 'fresh.txt'));
  const restoredAll = await run(['restore', '-all', '@1']);
  if (restoredAll.code !== 0) return finish(1, 'FAIL: restore -all @1: ' + restoredAll.out);
  if (read('keep.txt') !== 'keep v1\n' || read('gone.txt') !== 'gone v1\n')
    return finish(1, 'FAIL: restore -all did not write the snapshot files');
  if (read('fresh.txt') !== null)
    return finish(1, 'FAIL: restore -all @1 wrote a file that only exists in @2');

  return finish(0, 'RESTORE_DIFF_RESULT=PASS');
})().catch((e) => finish(1, 'FAIL: ' + (e && e.stack ? e.stack : e)));
