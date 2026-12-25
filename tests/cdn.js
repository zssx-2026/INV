#!/usr/bin/env node
// Tests `inv cdn <path> [port]`: a published file, the connection banner, the
// one-second stats line, a full download and a Range request.
//
//   node tests/cdn.js
'use strict';
const fs = require('fs');
const os = require('os');
const path = require('path');
const http = require('http');
const { spawn } = require('child_process');

const ROOT = path.resolve(__dirname, '..');
const INV = path.join(ROOT, 'dist', 'inv.exe');
if (!fs.existsSync(INV)) { console.error('FAIL: ' + INV + ' missing (build first)'); process.exit(2); }

const appdata = fs.mkdtempSync(path.join(os.tmpdir(), 'inv-cdn-'));
const arch = fs.mkdtempSync(path.join(os.tmpdir(), 'inv-cdn-arch-'));
const port = 8900 + (Date.now() % 400);
let child = null;
const finish = (code, msg) => {
  if (child) { try { child.kill(); } catch (e) {} }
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
const fetchAll = (headers) => new Promise((resolve, reject) => {
  const req = http.get({ host: '127.0.0.1', port, path: '/blob.bin', headers: headers || {} }, (res) => {
    const chunks = [];
    res.on('data', (d) => chunks.push(d));
    res.on('end', () => resolve({ status: res.statusCode, headers: res.headers, body: Buffer.concat(chunks) }));
  });
  req.on('error', reject);
  req.setTimeout(20000, () => req.destroy(new Error('timeout')));
});
const sleep = (ms) => new Promise((r) => setTimeout(r, ms));

(async () => {
  if ((await run(['clear'])).code !== 0) return finish(1, 'FAIL: inv clear');
  if ((await run(['init'])).code !== 0) return finish(1, 'FAIL: inv init');

  const payload = Buffer.alloc(1500000);
  for (let i = 0; i < payload.length; i++) payload[i] = i % 251;
  fs.writeFileSync(path.join(arch, 'blob.bin'), payload);
  if ((await run(['reg', '.'])).code !== 0) return finish(1, 'FAIL: inv reg');

  let log = '';
  child = spawn(INV, ['cdn', 'blob.bin', String(port), '-duration', '15'], {
    cwd: arch,
    env: Object.assign({}, process.env, { APPDATA: appdata, INV_TOKEN: '' }),
    windowsHide: true,
  });
  child.stdout.on('data', (d) => { log += d.toString(); });
  child.stderr.on('data', (d) => { log += d.toString(); });
  const exited = new Promise((resolve) => child.on('exit', resolve));

  let ready = false;
  for (let i = 0; i < 40; ++i) {
    if (/was published/.test(log)) { ready = true; break; }
    await sleep(150);
  }
  if (!ready) return finish(1, 'FAIL: cdn never announced the file: ' + log);

  const full = await fetchAll();
  if (full.status !== 200) return finish(1, 'FAIL: cdn answered ' + full.status);
  if (Number(full.headers['content-length']) !== payload.length)
    return finish(1, 'FAIL: wrong content-length ' + full.headers['content-length']);
  if (!full.body.equals(payload)) return finish(1, 'FAIL: the downloaded bytes differ');

  const ranged = await fetchAll({ Range: 'bytes=100-199' });
  if (ranged.status !== 206 || ranged.body.length !== 100)
    return finish(1, 'FAIL: range request: ' + ranged.status + ' ' + ranged.body.length);
  if (!ranged.body.equals(payload.subarray(100, 200))) return finish(1, 'FAIL: range bytes differ');
  if (!/bytes 100-199\/1500000/.test(String(ranged.headers['content-range'])))
    return finish(1, 'FAIL: content-range header: ' + ranged.headers['content-range']);

  await sleep(1600);
  const announced = /File \[blob\.bin\] was published\./.test(log);
  const connected = /One device from 127\.0\.0\.1 has connected\./.test(log);
  const stats = /sent\s+devices: \d+\s+up: \d+s/.test(log);
  const sizeLine = /file: blob\.bin \(/.test(log);
  if (!announced || !connected || !stats || !sizeLine)
    return finish(1, 'FAIL: cdn output lines: announced=' + announced + ' connected=' + connected +
      ' stats=' + stats + ' size=' + sizeLine + '\n' + log);

  child.kill();
  await exited;
  child = null;

  const missing = await run(['cdn', 'nope.bin', String(port + 1), '-duration', '1']);
  if (missing.code === 0) return finish(1, 'FAIL: cdn published a missing file');

  const noArg = await run(['cdn']);
  if (noArg.code === 0) return finish(1, 'FAIL: cdn without a path succeeded');

  return finish(0, 'CDN_RESULT=PASS');
})().catch((e) => finish(1, 'FAIL: ' + (e && e.stack ? e.stack : e)));

setTimeout(() => finish(1, 'FAIL: timed out'), 120000);
