#!/usr/bin/env node
// Tests `inv snapshot -m`, `inv status -json` and the web commit endpoint
// (POST /api/commit) that the compare page drives.
//
// Throwaway archive in a temp folder: no external network.
//
//   node tests/snapshot-web.js
'use strict';
const fs = require('fs');
const os = require('os');
const path = require('path');
const http = require('http');
const { spawn } = require('child_process');

const ROOT = path.resolve(__dirname, '..');
const INV = path.join(ROOT, 'dist', 'inv.exe');
if (!fs.existsSync(INV)) { console.error('FAIL: ' + INV + ' missing (build first)'); process.exit(2); }

const appdata = fs.mkdtempSync(path.join(os.tmpdir(), 'inv-snap-'));
const arch = fs.mkdtempSync(path.join(os.tmpdir(), 'inv-snap-arch-'));
const port = 8800 + (process.pid % 300);
let server = null;

const finish = (code, msg) => {
  try { server && server.kill(); } catch (e) {}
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
const postJson = (p, obj) => new Promise((resolve, reject) => {
  const body = JSON.stringify(obj);
  const req = http.request({
    host: '127.0.0.1', port, path: p, method: 'POST', timeout: 8000,
    headers: { 'Content-Type': 'application/json', 'Content-Length': Buffer.byteLength(body) },
  }, (res) => {
    let out = '';
    res.on('data', (d) => { out += d; });
    res.on('end', () => resolve({ status: res.statusCode, body: out }));
  });
  req.on('error', reject);
  req.on('timeout', () => req.destroy(new Error('timeout')));
  req.end(body);
});
const get = (p) => new Promise((resolve, reject) => {
  const req = http.get({ host: '127.0.0.1', port, path: p, timeout: 8000 }, (res) => {
    let body = '';
    res.on('data', (d) => { body += d; });
    res.on('end', () => resolve({ status: res.statusCode, body }));
  });
  req.on('error', reject);
  req.on('timeout', () => req.destroy(new Error('timeout')));
});
const sleep = (ms) => new Promise((r) => setTimeout(r, ms));

(async () => {
  if ((await run(['clear'])).code !== 0) return finish(1, 'FAIL: inv clear');
  if ((await run(['init'])).code !== 0) return finish(1, 'FAIL: inv init');
  fs.writeFileSync(path.join(arch, 'a.txt'), 'one\n');
  if ((await run(['reg', '.'])).code !== 0) return finish(1, 'FAIL: inv reg');

  // ---- status -json on a clean tree -----------------------------------
  const clean = await run(['status', '-json']);
  if (clean.code !== 0) return finish(1, 'FAIL: status -json exit ' + clean.code);
  let doc;
  try { doc = JSON.parse(clean.out); } catch (e) { return finish(1, 'FAIL: status -json is not JSON: ' + clean.out.slice(0, 200)); }
  if (doc.dirty !== false || doc.archive !== path.basename(arch))
    return finish(1, 'FAIL: clean status -json wrong: ' + JSON.stringify(doc).slice(0, 200));
  if (!doc.branch || !doc.head_id) return finish(1, 'FAIL: status -json missing branch/head');

  // ---- status -json sees a modification -------------------------------
  fs.appendFileSync(path.join(arch, 'a.txt'), 'two\n');
  fs.writeFileSync(path.join(arch, 'b.txt'), 'new\n');
  const dirty = await run(['status', '-json']);
  const d = JSON.parse(dirty.out);
  if (d.dirty !== true) return finish(1, 'FAIL: dirty status -json says clean');
  if (!d.modified.some((e) => e.path === 'a.txt')) return finish(1, 'FAIL: modified list misses a.txt');
  if (!d.added.some((e) => e.path === 'b.txt')) return finish(1, 'FAIL: added list misses b.txt');

  // ---- snapshot -m -----------------------------------------------------
  const snap = await run(['snapshot', '-m', 'labelled commit']);
  if (snap.code !== 0) return finish(1, 'FAIL: inv snapshot -m: ' + snap.out);
  const log = await run(['log', '-oneline']);
  if (!/labelled commit/.test(log.out)) return finish(1, 'FAIL: snapshot message not in log: ' + log.out);
  const after = await run(['status', '-json']);
  if (JSON.parse(after.out).dirty !== false) return finish(1, 'FAIL: tree still dirty after snapshot -m');

  // ---- web commit ------------------------------------------------------
  fs.appendFileSync(path.join(arch, 'a.txt'), 'three\n');
  server = spawn(INV, ['serve', '-port', String(port)], {
    cwd: arch,
    env: Object.assign({}, process.env, { APPDATA: appdata, INV_TOKEN: '' }),
    windowsHide: true,
  });
  server.stdout.on('data', () => {});
  server.stderr.on('data', () => {});
  let up = false;
  for (let i = 0; i < 40; ++i) {
    try { const r = await get('/compare'); if (r.status === 200) { up = true; break; } } catch (e) {}
    await sleep(250);
  }
  if (!up) return finish(1, 'FAIL: server did not start');

  const cmp = await get('/compare');
  if (!/doCommit\(\)/.test(cmp.body)) return finish(1, 'FAIL: compare page has no commit form');

  const commit = await postJson('/api/commit', { message: 'committed from the web' });
  if (commit.status !== 200 || !/"ok":true/.test(commit.body))
    return finish(1, 'FAIL: /api/commit: ' + commit.body);

  const log2 = await run(['log', '-oneline']);
  if (!/committed from the web/.test(log2.out))
    return finish(1, 'FAIL: web commit did not reach the archive: ' + log2.out);
  const clean2 = await run(['status', '-json']);
  if (JSON.parse(clean2.out).dirty !== false)
    return finish(1, 'FAIL: tree still dirty after the web commit');

  const badOpt = await run(['snapshot', '-bogus']);
  if (badOpt.code === 0 || !/Unknown option|不支持选项/.test(badOpt.out))
    return finish(1, 'FAIL: snapshot accepted an unknown option');

  finish(0, 'PASS: inv snapshot -m, status -json and the web commit endpoint work');
})();

setTimeout(() => finish(1, 'FAIL: timed out'), 150000);
