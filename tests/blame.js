#!/usr/bin/env node
// Tests `inv blame <path> [@seq]`: which snapshot last touched each line.
//
// Three snapshots: @1 writes three lines, @2 rewrites the middle one, @3
// appends a line. Untouched lines must keep @1, the rewritten line @2, the
// appended line @3 — the whole point of attribution.
//
//   node tests/blame.js
'use strict';
const fs = require('fs');
const os = require('os');
const path = require('path');
const { spawn } = require('child_process');

const ROOT = path.resolve(__dirname, '..');
const INV = path.join(ROOT, 'dist', 'inv.exe');
if (!fs.existsSync(INV)) { console.error('FAIL: ' + INV + ' missing (build first)'); process.exit(2); }

const appdata = fs.mkdtempSync(path.join(os.tmpdir(), 'inv-blame-'));
const arch = fs.mkdtempSync(path.join(os.tmpdir(), 'inv-blame-arch-'));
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
const json = (text) => {
  const start = text.indexOf('{');
  const end = text.lastIndexOf('}');
  return start < 0 || end < 0 ? null : JSON.parse(text.slice(start, end + 1));
};
// "@2  abcd1234  3  text" -> { seq: 2, number: 3, text }
const row = (line) => {
  const m = /^@(\d+)\s+(\S+)\s+(\d+)\s\s(.*)$/.exec(line.trim());
  return m ? { seq: Number(m[1]), sha: m[2], number: Number(m[3]), text: m[4] } : null;
};

(async () => {
  if ((await run(['clear'])).code !== 0) return finish(1, 'FAIL: inv clear');
  if ((await run(['init'])).code !== 0) return finish(1, 'FAIL: inv init');

  const file = path.join(arch, 'src', 'mod.txt');
  fs.mkdirSync(path.dirname(file), { recursive: true });
  fs.writeFileSync(file, 'one\ntwo\nthree\n');
  if ((await run(['reg', '.'])).code !== 0) return finish(1, 'FAIL: reg @1');
  fs.writeFileSync(file, 'one\nTWO\nthree\n');
  if ((await run(['reg', '.'])).code !== 0) return finish(1, 'FAIL: reg @2');
  fs.writeFileSync(file, 'one\nTWO\nthree\nfour\n');
  if ((await run(['reg', '.'])).code !== 0) return finish(1, 'FAIL: reg @3');

  // --- text output -------------------------------------------------------
  const head = await run(['blame', 'src/mod.txt']);
  if (head.code !== 0) return finish(1, 'FAIL: blame: ' + head.out);
  const rows = head.out.split(/\r?\n/).filter((l) => l.trim()).map(row);
  if (rows.length !== 4) return finish(1, 'FAIL: blame printed ' + rows.length + ' rows: ' + head.out);
  const want = ['one', 'TWO', 'three', 'four'];
  const wantSeq = [1, 2, 1, 3];
  for (let i = 0; i < 4; i++) {
    if (!rows[i] || rows[i].text !== want[i] || rows[i].seq !== wantSeq[i] || rows[i].number !== i + 1)
      return finish(1, 'FAIL: blame row ' + (i + 1) + ': ' + JSON.stringify(rows[i]));
    if (!/^[0-9a-f]{8}$/.test(rows[i].sha))
      return finish(1, 'FAIL: blame row ' + (i + 1) + ' has no 8-char sha: ' + rows[i].sha);
  }

  // Windows separators are accepted, and a leading ./ is ignored.
  const winPath = await run(['blame', 'src\\mod.txt']);
  if (winPath.code !== 0 || winPath.out !== head.out)
    return finish(1, 'FAIL: blame with a backslash path: ' + winPath.out);

  // --- historical target -------------------------------------------------
  const at2 = await run(['blame', 'src/mod.txt', '@2']);
  const rows2 = at2.out.split(/\r?\n/).filter((l) => l.trim()).map(row);
  if (rows2.length !== 3 || rows2[2].seq !== 1 || rows2[1].seq !== 2)
    return finish(1, 'FAIL: blame @2: ' + at2.out);

  // --- JSON --------------------------------------------------------------
  const asJson = json((await run(['blame', 'src/mod.txt', '-json'])).out);
  if (!asJson || asJson.seq !== 3 || asJson.path !== 'src/mod.txt' || !Array.isArray(asJson.lines))
    return finish(1, 'FAIL: blame -json head: ' + JSON.stringify(asJson && asJson.path));
  if (asJson.lines.length !== 4) return finish(1, 'FAIL: blame -json line count');
  if (asJson.lines[1].seq !== 2 || asJson.lines[1].text !== 'TWO' || asJson.lines[3].seq !== 3)
    return finish(1, 'FAIL: blame -json attribution: ' + JSON.stringify(asJson.lines[1]));
  if (typeof asJson.lines[0].message !== 'string' || !asJson.lines[0].sha)
    return finish(1, 'FAIL: blame -json is missing the snapshot id/message');

  // --- errors ------------------------------------------------------------
  const missing = await run(['blame', 'nothing.txt']);
  if (missing.code === 0 || !/No such path/.test(missing.out))
    return finish(1, 'FAIL: blame of a missing path: ' + missing.out);

  const noPath = await run(['blame']);
  if (noPath.code === 0) return finish(1, 'FAIL: blame without a path succeeded');

  const badSeq = await run(['blame', 'src/mod.txt', '@9']);
  if (badSeq.code === 0 || !/@9/.test(badSeq.out))
    return finish(1, 'FAIL: blame of a missing snapshot: ' + badSeq.out);

  // A deleted file has no attribution at head.
  fs.rmSync(path.join(arch, 'src'), { recursive: true, force: true });
  if ((await run(['reg', '.'])).code !== 0) return finish(1, 'FAIL: reg @4');
  const deleted = await run(['blame', 'src/mod.txt']);
  if (deleted.code === 0 || !/No such path/.test(deleted.out))
    return finish(1, 'FAIL: blame of a deleted path: ' + deleted.out);

  return finish(0, 'BLAME_RESULT=PASS');
})().catch((e) => finish(1, 'FAIL: ' + (e && e.stack ? e.stack : e)));
