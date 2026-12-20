#!/usr/bin/env node
// Tests `inv serve`: the web surface really serves the archive, the tag API
// mutates it, and the compare/search pages answer.
//
// Throwaway archive in a temp folder, ephemeral port: no external network.
//
//   node tests/serve.js
'use strict';
const fs = require('fs');
const os = require('os');
const path = require('path');
const http = require('http');
const { spawn } = require('child_process');

const ROOT = path.resolve(__dirname, '..');
const INV = path.join(ROOT, 'dist', 'inv.exe');
if (!fs.existsSync(INV)) { console.error('FAIL: ' + INV + ' missing (build first)'); process.exit(2); }

const appdata = fs.mkdtempSync(path.join(os.tmpdir(), 'inv-serve-'));
const arch = fs.mkdtempSync(path.join(os.tmpdir(), 'inv-serve-arch-'));
const port = 8400 + (Date.now() % 500);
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
const get = (p) => new Promise((resolve, reject) => {
  const req = http.get({ host: '127.0.0.1', port, path: p, timeout: 5000 }, (res) => {
    let body = '';
    res.on('data', (d) => { body += d; });
    res.on('end', () => resolve({ status: res.statusCode, body }));
  });
  req.on('error', reject);
  req.on('timeout', () => req.destroy(new Error('timeout')));
});
const postJson = (p, obj) => new Promise((resolve, reject) => {
  const body = JSON.stringify(obj);
  const req = http.request({
    host: '127.0.0.1', port, path: p, method: 'POST', timeout: 5000,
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
const sleep = (ms) => new Promise((r) => setTimeout(r, ms));

(async () => {
  if ((await run(['clear'])).code !== 0) return finish(1, 'FAIL: inv clear');
  if ((await run(['init'])).code !== 0) return finish(1, 'FAIL: inv init');
  fs.writeFileSync(path.join(arch, 'a.txt'), 'hello\n');
  fs.mkdirSync(path.join(arch, 'src'));
  fs.writeFileSync(path.join(arch, 'src', 'a.c'), 'int a;\n');
  if ((await run(['reg', '.'])).code !== 0) return finish(1, 'FAIL: inv reg');
  if ((await run(['tag', 'v1'])).code !== 0) return finish(1, 'FAIL: inv tag v1');
  fs.appendFileSync(path.join(arch, 'a.txt'), 'changed\n');

  server = spawn(INV, ['serve', '-port', String(port)], {
    cwd: arch,
    env: Object.assign({}, process.env, { APPDATA: appdata, INV_TOKEN: '' }),
    windowsHide: true,
  });
  server.stdout.on('data', () => {});
  server.stderr.on('data', () => {});

  let up = false;
  for (let i = 0; i < 40; ++i) {
    try { const r = await get('/'); if (r.status === 200) { up = true; break; } } catch (e) {}
    await sleep(250);
  }
  if (!up) return finish(1, 'FAIL: server did not answer on port ' + port);

  const home = await get('/');
  if (home.status !== 200 || !/a\.txt/.test(home.body))
    return finish(1, 'FAIL: home page does not list the tracked file');

  const tags = await get('/tags');
  if (tags.status !== 200 || !/>v1</.test(tags.body))
    return finish(1, 'FAIL: /tags does not show the tag: ' + tags.body.slice(0, 200));

  const cmp = await get('/compare');
  if (cmp.status !== 200 || !/a\.txt/.test(cmp.body) || !/>M</.test(cmp.body))
    return finish(1, 'FAIL: /compare does not report the modified file');

  const search = await get('/search?q=a.txt');
  if (search.status !== 200 || !/a\.txt/.test(search.body))
    return finish(1, 'FAIL: /search did not find the file');

  const inlineDiff = await get('/compare');
  if (!/class="dl (add|del)"/.test(inlineDiff.body))
    return finish(1, 'FAIL: /compare has no inline diff rows');

  const apiDiff = await get('/api/diff');
  if (apiDiff.status !== 200) return finish(1, 'FAIL: /api/diff status ' + apiDiff.status);
  let diffDoc;
  try { diffDoc = JSON.parse(apiDiff.body); } catch (e) { return finish(1, 'FAIL: /api/diff is not JSON'); }
  if (!Array.isArray(diffDoc.changes) || !diffDoc.changes.some((c) => c.path === 'a.txt'))
    return finish(1, 'FAIL: /api/diff missed the modified file');
  const blob = await get('/blob?branch=/' + path.basename(arch) + '&seq=1&path=a.txt');
  if (blob.status !== 200 || !/hello/.test(blob.body))
    return finish(1, 'FAIL: /blob did not show the snapshot content');
  const hist = await get('/history');
  if (hist.status !== 200 || !/register/.test(hist.body))
    return finish(1, 'FAIL: /history does not list the snapshot');

  const created = await postJson('/api/tag', { name: 'fromweb', seq: '@1' });
  if (created.status !== 200 || !/"ok":true/.test(created.body))
    return finish(1, 'FAIL: /api/tag create: ' + created.body);
  const afterCreate = await get('/tags');
  if (!/>fromweb</.test(afterCreate.body)) return finish(1, 'FAIL: created tag missing from /tags');

  const removed = await postJson('/api/untag', { name: 'fromweb' });
  if (removed.status !== 200 || !/"ok":true/.test(removed.body))
    return finish(1, 'FAIL: /api/untag: ' + removed.body);
  const afterRemove = await get('/tags');
  if (/>fromweb</.test(afterRemove.body)) return finish(1, 'FAIL: tag survived /api/untag');

  const missingTag = await postJson('/api/untag', { name: 'nope' });
  if (missingTag.status !== 404) return finish(1, 'FAIL: deleting a missing tag should 404');

  finish(0, 'PASS: inv serve pages, search and tag API work');
})();

setTimeout(() => finish(1, 'FAIL: timed out'), 120000);
