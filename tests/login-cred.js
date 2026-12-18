#!/usr/bin/env node
// Tests `inv login -status` / `-logout` after an approval, including exit codes.
//
// Runs a real approval against a stub site (same shape as login-e2e), then
// checks the credential through the CLI: signed-in (exit 0), signed-out
// (exit 0), and not-signed-in (exit 1). No network, no build required.
//
//   node tests/login-cred.js
'use strict';
const http = require('http');
const fs = require('fs');
const os = require('os');
const path = require('path');
const { spawn } = require('child_process');

const ROOT = path.resolve(__dirname, '..');
const INV = path.join(ROOT, 'dist', 'inv.exe');
if (!fs.existsSync(INV)) { console.error('FAIL: ' + INV + ' missing (build first)'); process.exit(2); }

const appdata = fs.mkdtempSync(path.join(os.tmpdir(), 'inv-login-cred-'));
let stub;
let failed = false;
const finish = (code, msg) => {
  try { stub && stub.close(); } catch (e) {}
  try { fs.rmSync(appdata, { recursive: true, force: true }); } catch (e) {}
  console.log(msg);
  process.exit(code);
};
const run = (args, onOut) => new Promise((resolve) => {
  const c = spawn(INV, args, { env: Object.assign({}, process.env, { APPDATA: appdata }), windowsHide: true });
  let out = '';
  c.stdout.on('data', (d) => { out += d.toString(); onOut && onOut(out); });
  c.stderr.on('data', (d) => { out += d.toString(); onOut && onOut(out); });
  c.on('exit', (code) => resolve({ code, out }));
});

stub = http.createServer((req, res) => {
  if (req.url.startsWith('/api/auth/token')) { res.writeHead(405); res.end('no'); return; }
  if (req.url.startsWith('/login/')) { res.writeHead(200, { 'content-type': 'text/html' }); res.end('stub'); return; }
  res.writeHead(404); res.end('nope');
});

stub.listen(0, '127.0.0.1', async () => {
  const port = stub.address().port;
  const base = 'http://127.0.0.1:' + port + '/infinity';

  const bad = await run(['login', '-infinity', base, '-page', 'nope']);
  if (bad.code !== 2 || !/Unknown sign-in page/.test(bad.out))
    return finish(1, 'FAIL: unknown -page (exit ' + bad.code + '). Output:\n' + bad.out);

  const help = await run(['login', '-help']);
  if (help.code !== 0 || !/-page/.test(help.out) || /Sign in to Infinity/.test(help.out))
    return finish(1, 'FAIL: login -help (exit ' + help.code + '). Output:\n' + help.out);

  let seeked = false;
  let sawOloginUrl = false;
  const login = run(['login', '-infinity', base, '-page', 'ologin'], (out) => {
    if (/\/login\/\?redirecturl=/.test(out)) sawOloginUrl = true;
    if (seeked) return;
    const m = out.match(/127\.0\.0\.1%3A(\d+)%2Fcallback/);
    if (!m) return;
    seeked = true;
    const cb = http.request({ host: '127.0.0.1', port: m[1], path: '/callback?token=ioat-test&auther=INV%20Designer&status=approved', method: 'GET' }, (r) => r.resume());
    cb.on('error', (e) => finish(1, 'FAIL: callback error: ' + e.message));
    cb.end();
  });
  const res = await login;
  if (!sawOloginUrl) return finish(1, 'FAIL: -page ologin did not build /login/?url. Output:\n' + res.out);
  if (!/Infinity sign-in approved/.test(res.out)) return finish(1, 'FAIL: login did not approve. Output:\n' + res.out);

  const st1 = await run(['login', '-infinity', base, '-status']);
  if (st1.code !== 0 || !/Signed in to 127\.0\.0\.1:\d+ as INV Designer/.test(st1.out))
    return finish(1, 'FAIL: -status after login (exit ' + st1.code + '). Output:\n' + st1.out);

  const rem = await run(['remote']);
  if (!/sign-in\s+127\.0\.0\.1:\d+\s+as INV Designer/.test(rem.out))
    return finish(1, 'FAIL: inv remote did not list the sign-in. Output:\n' + rem.out);

  const doc = await run(['doctor']);
  if (!/sign-in\s+127\.0\.0\.1:\d+ as INV Designer/.test(doc.out))
    return finish(1, 'FAIL: inv doctor did not list the sign-in. Output:\n' + doc.out);

  const again = await run(['login', '-infinity', base]);
  if (again.code !== 0 || !/Already signed in/.test(again.out) || /redirecturl/.test(again.out))
    return finish(1, 'FAIL: re-running login was not a no-op (exit ' + again.code + '). Output:\n' + again.out);

  const lo = await run(['login', '-infinity', base, '-logout']);
  if (lo.code !== 0 || !/Signed out of/.test(lo.out))
    return finish(1, 'FAIL: -logout (exit ' + lo.code + '). Output:\n' + lo.out);

  const st2 = await run(['login', '-infinity', base, '-status']);
  if (st2.code !== 1 || !/Not signed in to/.test(st2.out))
    return finish(1, 'FAIL: -status after logout (exit ' + st2.code + '). Output:\n' + st2.out);

  const rem2 = await run(['remote']);
  if (!/sign-in\s+not signed in/.test(rem2.out))
    return finish(1, 'FAIL: inv remote still lists a credential after logout. Output:\n' + rem2.out);

  finish(0, 'PASS: -status exit 0/1 and -logout clear the credential');
});

setTimeout(() => finish(1, 'FAIL: timed out'), 20000);
