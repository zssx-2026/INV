#!/usr/bin/env node
// Tests `inv stats` (text and -json).
//
//   node tests/stats.js
'use strict';
const fs = require('fs');
const os = require('os');
const path = require('path');
const { spawn } = require('child_process');

const ROOT = path.resolve(__dirname, '..');
const INV = path.join(ROOT, 'dist', 'inv.exe');
if (!fs.existsSync(INV)) { console.error('FAIL: ' + INV + ' missing (build first)'); process.exit(2); }

const appdata = fs.mkdtempSync(path.join(os.tmpdir(), 'inv-stats-'));
const arch = fs.mkdtempSync(path.join(os.tmpdir(), 'inv-stats-arch-'));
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
const json = (text) => {
  const start = text.indexOf('{');
  const end = text.lastIndexOf('}');
  return start < 0 || end < 0 ? null : JSON.parse(text.slice(start, end + 1));
};

(async () => {
  if ((await run(['clear'])).code !== 0) return finish(1, 'FAIL: inv clear');
  if ((await run(['init'])).code !== 0) return finish(1, 'FAIL: inv init');
  fs.writeFileSync(path.join(arch, 'big.bin'), Buffer.alloc(200000, 7));
  fs.writeFileSync(path.join(arch, 'small.txt'), 'hi\n');
  if ((await run(['reg', '.'])).code !== 0) return finish(1, 'FAIL: inv reg');

  const text = await run(['stats']);
  if (text.code !== 0) return finish(1, 'FAIL: stats: ' + text.out);
  if (!/Branches: \d+, snapshots: \d+/.test(text.out) || !/Objects: \d+ on disk/.test(text.out))
    return finish(1, 'FAIL: stats lines: ' + text.out);
  if (!/Newest tree: 2 files/.test(text.out)) return finish(1, 'FAIL: newest tree count: ' + text.out);
  if (!/Largest:[\s\S]*big\.bin/.test(text.out)) return finish(1, 'FAIL: largest list: ' + text.out);

  const doc = json((await run(['stats', '-json'])).out);
  if (!doc || doc.newest_files !== 2 || doc.objects < 2 || doc.stored_bytes <= 0)
    return finish(1, 'FAIL: stats -json: ' + JSON.stringify(doc));
  if (!Array.isArray(doc.largest) || doc.largest.length !== 2 || doc.largest[0].path !== 'big.bin')
    return finish(1, 'FAIL: stats -json largest: ' + JSON.stringify(doc.largest));

  // 2.7.0: -path narrows the newest-tree counts to one folder.
  fs.mkdirSync(path.join(arch, 'docs'), { recursive: true });
  fs.writeFileSync(path.join(arch, 'docs', 'note.md'), 'note\n');
  if ((await run(['reg', '.'])).code !== 0) return finish(1, 'FAIL: reg for -path');
  const scopedDoc = json((await run(['stats', '-path', 'docs/', '-json'])).out);
  if (!scopedDoc || scopedDoc.newest_files !== 1 || scopedDoc.path !== 'docs/')
    return finish(1, 'FAIL: stats -path: ' + JSON.stringify(scopedDoc));
  const scopedText = await run(['stats', '-path', 'docs/']);
  if (!scopedText.out.includes('Newest tree (docs/): 1 files'))
    return finish(1, 'FAIL: stats -path text: ' + scopedText.out);

  const outside = await run(['stats', '-json']);
  if (outside.code !== 0) return finish(1, 'FAIL: stats -json exit code');

  return finish(0, 'STATS_RESULT=PASS');
})().catch((e) => finish(1, 'FAIL: ' + (e && e.stack ? e.stack : e)));
