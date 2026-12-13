#!/usr/bin/env node
// End-to-end test for `inv login` against a stub Infinity.Inc SPA.
//
// Runs the real dist/inv.exe with -infinity pointed at a local stub server that
// mimics the serverless site (no /api/auth/token, a /login/ page), parses the
// loopback callback port out of the printed sign-in URL, then feeds an approval
// redirect back the way the site's views/auth.js does (token/auther/status).
//
// Passes when the CLI prints "Infinity sign-in approved" and writes a credential
// under the stub host. No network, no build required.
//
//   node tests/login-e2e.js
'use strict';
const http = require('http');
const fs = require('fs');
const os = require('os');
const path = require('path');
const { spawn } = require('child_process');

const ROOT = path.resolve(__dirname, '..');
const INV = path.join(ROOT, 'dist', 'inv.exe');
if (!fs.existsSync(INV)) { console.error('FAIL: ' + INV + ' missing (build first)'); process.exit(2); }

const appdata = fs.mkdtempSync(path.join(os.tmpdir(), 'inv-login-e2e-'));
let stub;
let child;
let failed = false;

function done(code, msg) {
  try { child && child.kill(); } catch (e) {}
  try { stub && stub.close(); } catch (e) {}
  try { fs.rmSync(appdata, { recursive: true, force: true }); } catch (e) {}
  console.log(msg);
  process.exit(code);
}

// Stub "site": no real /api/auth/token (return 405 like static host); serve /login/*.
stub = http.createServer((req, res) => {
  if (req.url.startsWith('/api/auth/token')) { res.writeHead(405); res.end('not allowed'); return; }
  if (req.url.startsWith('/login/')) { res.writeHead(200, { 'content-type': 'text/html' }); res.end('stub'); return; }
  res.writeHead(404); res.end('nope');
});
stub.listen(0, '127.0.0.1', () => {
  const stubPort = stub.address().port;
  child = spawn(INV, ['login', '-infinity', 'http://127.0.0.1:' + stubPort + '/infinity'], {
    env: Object.assign({}, process.env, { APPDATA: appdata }),
    windowsHide: true,
  });
  let out = '';
  let seeked = false;
  const onData = (d) => {
    out += d.toString();
    if (seeked) return;
    const m = out.match(/127\.0\.0\.1%3A(\d+)%2Fcallback/);
    if (!m) return;
    seeked = true;
    const cbPort = m[1];
    // Approve like the live site: redirect back with token/auther/status=approved.
    const cb = http.request({ host: '127.0.0.1', port: cbPort, path: '/callback?token=ioat-test&auther=INV%20Designer&status=approved', method: 'GET' }, (r) => { r.resume(); });
    cb.on('error', (e) => done(1, 'FAIL: callback error: ' + e.message));
    cb.end();
  };
  child.stdout.on('data', onData);
  child.stderr.on('data', onData);
  child.on('exit', (code) => {
    if (!/Infinity sign-in approved/.test(out)) return done(1, 'FAIL: approval not handled. Output:\n' + out);
    const creds = path.join(appdata, 'inv', 'credentials.json');
    let ok = false;
    try { const j = JSON.parse(fs.readFileSync(creds, 'utf8')); ok = j.hosts && j.hosts['127.0.0.1:' + stubPort]; } catch (e) {}
    if (!ok) return done(1, 'FAIL: credential not written. Output:\n' + out);
    done(0, 'PASS: inv login captured approval and stored the credential');
  });
  setTimeout(() => { if (!seeked) done(1, 'FAIL: sign-in URL/callback port not seen. Output:\n' + out); }, 15000);
});
