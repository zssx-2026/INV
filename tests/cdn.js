#!/usr/bin/env node
// Tests `inv cdn <path> [port]`: the published list, the timestamped console
// log, a full download, a Range request, the password gate, and the operator
// commands typed while the server runs (copy / add / del / refresh) in both
// languages.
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
const sleep = (ms) => new Promise((r) => setTimeout(r, ms));
const children = [];
const finish = (code, msg) => {
  for (const c of children) { try { c.kill(); } catch (e) {} }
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
const fetchPort = (p, reqPath, headers) => new Promise((resolve, reject) => {
  const req = http.get({ host: '127.0.0.1', port: p, path: reqPath, headers: headers || {} }, (res) => {
    const chunks = [];
    res.on('data', (d) => chunks.push(d));
    res.on('end', () => resolve({ status: res.statusCode, headers: res.headers, body: Buffer.concat(chunks) }));
  });
  req.on('error', reject);
  req.setTimeout(20000, () => req.destroy(new Error('timeout')));
});

/* Starts a cdn server, feeds it console commands, and collects its log. */
async function startCdn(args, commands, waitFor) {
  let log = '';
  const c = spawn(INV, args, {
    cwd: arch,
    env: Object.assign({}, process.env, { APPDATA: appdata, INV_TOKEN: '' }),
    windowsHide: true,
  });
  children.push(c);
  c.stdout.on('data', (d) => { log += d.toString(); });
  c.stderr.on('data', (d) => { log += d.toString(); });
  const exited = new Promise((resolve) => c.on('exit', resolve));
  for (const cmd of commands || []) {
    await sleep(120);
    c.stdin.write(cmd + '\n');
  }
  for (let i = 0; i < 60; ++i) {
    if (waitFor.test(log)) break;
    await sleep(150);
  }
  await sleep(300);
  return { child: c, exited, log: () => log };
}

(async () => {
  if ((await run(['clear'])).code !== 0) return finish(1, 'FAIL: inv clear');
  if ((await run(['init'])).code !== 0) return finish(1, 'FAIL: inv init');

  const payload = Buffer.alloc(1500000);
  for (let i = 0; i < payload.length; i++) payload[i] = i % 251;
  fs.writeFileSync(path.join(arch, 'blob.bin'), payload);
  fs.writeFileSync(path.join(arch, 'extra.txt'), 'extra\n');
  if ((await run(['reg', '.'])).code !== 0) return finish(1, 'FAIL: inv reg');

  // ---- 1) a single file: log shape, download, range ---------------------
  const srv = await startCdn(['cdn', 'blob.bin', String(port), '-duration', '25'], [], /is started on/);
  const boot = srv.log();
  if (!/\[\d\d:\d\d:\d\d\] Server starting\.\.\./.test(boot)) return finish(1, 'FAIL: no start line: ' + boot);
  if (!/\[\d\d:\d\d:\d\d\] Server is started on \d+\./.test(boot)) return finish(1, 'FAIL: no started line: ' + boot);
  if (!/File URLs:/.test(boot) ||
      !/Filename\(Click to copy\)\s+FileID\(Click to copy\)\s+URL\(Click to copy\)/.test(boot))
    return finish(1, 'FAIL: no file table header: ' + boot);
  if (!/blob\.bin\s+1\s+http:\/\/[^\s]+\/blob\.bin/.test(boot))
    return finish(1, 'FAIL: no file row with id 1: ' + boot);
  if (!/Page URL\(Click to copy\):/.test(boot) || !/Local URL:/.test(boot))
    return finish(1, 'FAIL: no page/local url lines: ' + boot);
  if (!/Listening on 0\.0\.0\.0:\d+/.test(boot) || !/LAN URL: http:\/\//.test(boot) ||
      !/Wildcard URL: http:\/\/0\.0\.0\.0:/.test(boot))
    return finish(1, 'FAIL: default listeners not advertised: ' + boot);

  const full = await fetchPort(port, '/blob.bin');
  if (full.status !== 200 || !full.body.equals(payload)) return finish(1, 'FAIL: full download mismatch');
  // 2.11.0: the response carries an ETag and a conditional request gets 304.
  const etag = full.headers['etag'];
  if (!etag) return finish(1, 'FAIL: no ETag header');
  const notModified = await fetchPort(port, '/blob.bin', { 'If-None-Match': etag });
  if (notModified.status !== 304)
    return finish(1, 'FAIL: If-None-Match should answer 304, got ' + notModified.status);

  const ranged = await fetchPort(port, '/blob.bin', { Range: 'bytes=100-199' });
  if (ranged.status !== 206 || ranged.body.length !== 100 || !ranged.body.equals(payload.subarray(100, 200)))
    return finish(1, 'FAIL: range request: ' + ranged.status);

  await sleep(1300);
  const mid = srv.log();
  if (!/An device from 127\.0\.0\.1 has connected to http:\/\/[^\s]+/.test(mid))
    return finish(1, 'FAIL: no connection line: ' + mid);
  if (!/File status:\[normal\] Download speed:\[[^\]]+\] Upload speed:\[[^\]]+\] Connection:\[\s*\d+\]/.test(mid))
    return finish(1, 'FAIL: no status line: ' + mid);

  // ---- 2) console commands on the running server ------------------------
  srv.child.stdin.write('copy.url.all\n');
  await sleep(200);
  srv.child.stdin.write('add.path ' + path.join(arch, 'extra.txt') + '\n');
  await sleep(200);
  srv.child.stdin.write('refresh.file.data.all\n');
  await sleep(200);
  srv.child.stdin.write('refresh.file.status.all\n');
  await sleep(200);
  srv.child.stdin.write('copy.fileid.all\n');
  await sleep(200);
  srv.child.stdin.write('del.name extra.txt\n');
  await sleep(200);
  const log2 = srv.log();
  if (!/1 file\(s\) url is\/are copied\./.test(log2)) return finish(1, 'FAIL: copy.url.all: ' + log2);
  if (!/1 file\(s\) is\/are added\./.test(log2)) return finish(1, 'FAIL: add.path: ' + log2);
  if (!/2 file\(s\) data is\/are refreshed\./.test(log2)) return finish(1, 'FAIL: refresh data: ' + log2);
  if (!/2 file\(s\) status is\/are refreshed\./.test(log2)) return finish(1, 'FAIL: refresh status: ' + log2);
  if (!/2 file\(s\) ID is\/are copied\./.test(log2)) return finish(1, 'FAIL: copy.fileid.all: ' + log2);
  if (!/1 file\(s\) is\/are deleted\./.test(log2)) return finish(1, 'FAIL: del.name: ' + log2);
  srv.child.kill();
  await srv.exited;

  // ---- 3) Chinese console ------------------------------------------------
  const zh = await startCdn(['-lang', 'zh-cn', 'cdn', 'blob.bin', String(port + 1), '-duration', '12'],
    ['copy.url.all'], /已启动/);
  const zhLog = zh.log();
  if (!/服务器启动中……/.test(zhLog) || !/服务器已在 \d+ 上启动。/.test(zhLog))
    return finish(1, 'FAIL: zh start lines: ' + zhLog);
  if (!/文件链接：/.test(zhLog) || !/文件名（点击复制）/.test(zhLog) || !/本地链接：/.test(zhLog))
    return finish(1, 'FAIL: zh table: ' + zhLog);
  await sleep(1600);
  if (!/复制了1个文件的URL。/.test(zh.log()) || !/文件状态：\[normal\]/.test(zh.log()))
    return finish(1, 'FAIL: zh commands/status: ' + zh.log());
  zh.child.kill();
  await zh.exited;

  // ---- 4) a folder: listing page, nested file, 404 ----------------------
  fs.mkdirSync(path.join(arch, 'pub', 'sub'), { recursive: true });
  fs.writeFileSync(path.join(arch, 'pub', 'one.txt'), 'one\n');
  fs.writeFileSync(path.join(arch, 'pub', 'sub', 'two.txt'), 'two\n');
  const folderPort = port + 2;
  const folder = await startCdn(['cdn', 'pub', String(folderPort), '-duration', '20'], [], /is started on/);
  const listing = await fetchPort(folderPort, '/');
  const listingText = listing.body.toString();
  if (listing.status !== 200 || !/one\.txt/.test(listingText) || !/two\.txt/.test(listingText))
    return finish(1, 'FAIL: folder listing: ' + listingText.slice(0, 200));
  const nested = await fetchPort(folderPort, '/two.txt');
  if (nested.status !== 200 || nested.body.toString() !== 'two\n')
    return finish(1, 'FAIL: nested file: ' + nested.status + ' ' + nested.body.toString());
  const missing = await fetchPort(folderPort, '/nope.txt');
  if (missing.status !== 404) return finish(1, 'FAIL: missing file should 404: ' + missing.status);
  folder.child.kill();
  await folder.exited;

  // ---- 5) -password gates every request ---------------------------------
  const keyPort = port + 4;
  const keyed = await startCdn(['cdn', 'blob.bin', String(keyPort), '-password', 's3cret', '-duration', '15'],
    [], /is started on/);
  if ((await fetchPort(keyPort, '/blob.bin')).status !== 401)
    return finish(1, 'FAIL: password publish answered without the key');
  const withKey = await fetchPort(keyPort, '/blob.bin?k=s3cret');
  if (withKey.status !== 200 || !withKey.body.equals(payload))
    return finish(1, 'FAIL: password publish with the key: ' + withKey.status);
  keyed.child.kill();
  await keyed.exited;

  // 2.7.0: a file under a non-ASCII folder must still download (wide open).
  const cjkDir = path.join(arch, '丁陈子豪', '音乐');
  fs.mkdirSync(cjkDir, { recursive: true });
  fs.writeFileSync(path.join(cjkDir, 'Amimals.wav'), Buffer.alloc(400000, 3));
  const cjkPort = port + 8;
  const cjk = await startCdn(['cdn', path.join(cjkDir, 'Amimals.wav'), String(cjkPort), '-duration', '15'], [], /is started on/);
  const cjkRes = await fetchPort(cjkPort, '/Amimals.wav');
  if (cjkRes.status !== 200 || cjkRes.body.length !== 400000)
    return finish(1, 'FAIL: non-ASCII path download: ' + cjkRes.status + ' ' + cjkRes.body.length);
  cjk.child.kill();
  await cjk.exited;

  // 2.9.0: a 404 is logged as Error:[...] and repeated hits merge in one second.
  const errPort = port + 10;
  const errSrv = await startCdn(['cdn', 'blob.bin', String(errPort), '-duration', '15'], [], /is started on/);
  await fetchPort(errPort, '/missing-one.txt');
  await fetchPort(errPort, '/missing-one.txt');
  await sleep(2200);
  const errLog = errSrv.log();
  if (!errLog.includes('Error:[404 /missing-one.txt not found]') || !errLog.includes('] [2]'))
    return finish(1, 'FAIL: no 404 error log: ' + errSrv.log());
  errSrv.child.kill();
  await errSrv.exited;

  // 2.9.0: add.path accepts a wildcard.
  const globPort = port + 12;
  const globSrv = await startCdn(['cdn', 'blob.bin', String(globPort), '-duration', '12'], [], /is started on/);
  globSrv.child.stdin.write('add.path ' + path.join(arch, '*.txt') + '\n');
  await sleep(400);
  if (!/1 file\(s\) is\/are added\./.test(globSrv.log()))
    return finish(1, 'FAIL: add.path wildcard: ' + globSrv.log());
  globSrv.child.kill();
  await globSrv.exited;

  const absent = await run(['cdn', 'nope.bin', String(port + 6), '-duration', '1']);
  if (absent.code === 0) return finish(1, 'FAIL: cdn published a missing file');
  const noArg = await run(['cdn']);
  if (noArg.code === 0) return finish(1, 'FAIL: cdn without a path succeeded');

  return finish(0, 'CDN_RESULT=PASS');
})().catch((e) => finish(1, 'FAIL: ' + (e && e.stack ? e.stack : e)));

setTimeout(() => finish(1, 'FAIL: timed out'), 180000);
