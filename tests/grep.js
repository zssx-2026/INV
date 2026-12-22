#!/usr/bin/env node
// Tests `inv grep <pattern>`: content search over the head snapshot.
//
//   node tests/grep.js
'use strict';
const fs = require('fs');
const os = require('os');
const path = require('path');
const { spawn } = require('child_process');

const ROOT = path.resolve(__dirname, '..');
const INV = path.join(ROOT, 'dist', 'inv.exe');
if (!fs.existsSync(INV)) { console.error('FAIL: ' + INV + ' missing (build first)'); process.exit(2); }

const appdata = fs.mkdtempSync(path.join(os.tmpdir(), 'inv-grep-'));
const arch = fs.mkdtempSync(path.join(os.tmpdir(), 'inv-grep-arch-'));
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
  fs.mkdirSync(path.join(arch, 'src'));
  fs.writeFileSync(path.join(arch, 'src', 'a.c'), 'int main() {\n  return 0;\n}\n');
  fs.writeFileSync(path.join(arch, 'b.txt'), 'Hello World\nsecond line\n');
  fs.writeFileSync(path.join(arch, 'bin.dat'), 'x\u0000return\u0000y');
  if ((await run(['reg', '.'])).code !== 0) return finish(1, 'FAIL: inv reg');

  const hit = await run(['grep', 'return']);
  if (hit.code !== 0 || !/^src\/a\.c:2: +return 0;$/m.test(hit.out))
    return finish(1, 'FAIL: grep return: ' + hit.out);
  if (/bin\.dat/.test(hit.out)) return finish(1, 'FAIL: grep searched a binary file: ' + hit.out);

  const insensitive = await run(['grep', '-i', 'hello']);
  if (insensitive.code !== 0 || !/^b\.txt:1: Hello World$/m.test(insensitive.out))
    return finish(1, 'FAIL: grep -i: ' + insensitive.out);

  const scoped = await run(['grep', '-path', 'src/*', 'e']);
  if (scoped.code !== 0 || !/src\/a\.c/.test(scoped.out) || /b\.txt/.test(scoped.out))
    return finish(1, 'FAIL: grep -path: ' + scoped.out);

  const miss = await run(['grep', 'zzz-not-here']);
  if (miss.code === 0 || !/No matches/.test(miss.out))
    return finish(1, 'FAIL: grep with no match should exit non-zero: ' + miss.out);

  const asJson = await run(['grep', '-json', '-path', 'src/*', 'main']);
  const doc = json(asJson.out);
  if (!doc || doc.seq !== 1 || !Array.isArray(doc.hits) || doc.hits.length !== 1)
    return finish(1, 'FAIL: grep -json: ' + asJson.out.slice(0, 200));
  if (doc.hits[0].path !== 'src/a.c' || doc.hits[0].line !== 1)
    return finish(1, 'FAIL: grep -json hit: ' + JSON.stringify(doc.hits[0]));

  const badRegex = await run(['grep', '(']);
  if (badRegex.code === 0) return finish(1, 'FAIL: grep accepted an invalid pattern');

  const noPattern = await run(['grep']);
  if (noPattern.code === 0) return finish(1, 'FAIL: grep without a pattern succeeded');

  return finish(0, 'GREP_RESULT=PASS');
})().catch((e) => finish(1, 'FAIL: ' + (e && e.stack ? e.stack : e)));
