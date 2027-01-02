#!/usr/bin/env node
// Tests `inv export` (snapshot to a directory), the `inv log` filters
// (-since/-until/-grep) and `inv whoami` on an empty credential store.
//
// Builds a throwaway archive in a temp folder: no network, no build needed
// beyond dist/inv.exe.
//
//   node tests/export-log.js
'use strict';
const fs = require('fs');
const os = require('os');
const path = require('path');
const { spawn } = require('child_process');

const ROOT = path.resolve(__dirname, '..');
const INV = path.join(ROOT, 'dist', 'inv.exe');
if (!fs.existsSync(INV)) { console.error('FAIL: ' + INV + ' missing (build first)'); process.exit(2); }

const appdata = fs.mkdtempSync(path.join(os.tmpdir(), 'inv-export-'));
const arch = fs.mkdtempSync(path.join(os.tmpdir(), 'inv-export-arch-'));
const out1 = fs.mkdtempSync(path.join(os.tmpdir(), 'inv-export-out-'));
fs.rmSync(out1, { recursive: true, force: true });
const finish = (code, msg) => {
  try { fs.rmSync(appdata, { recursive: true, force: true }); } catch (e) {}
  try { fs.rmSync(arch, { recursive: true, force: true }); } catch (e) {}
  try { fs.rmSync(out1, { recursive: true, force: true }); } catch (e) {}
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

(async () => {
  const clear = await run(['clear']);
  if (clear.code !== 0) return finish(1, 'FAIL: inv clear: ' + clear.out);

  const init = await run(['init']);
  if (init.code !== 0) return finish(1, 'FAIL: inv init: ' + init.out);

  fs.writeFileSync(path.join(arch, 'a.txt'), 'alpha\n');
  fs.mkdirSync(path.join(arch, 'sub'));
  fs.writeFileSync(path.join(arch, 'sub', 'b.txt'), 'beta\n');
  const reg1 = await run(['reg', '.']);
  if (reg1.code !== 0) return finish(1, 'FAIL: inv reg: ' + reg1.out);

  fs.writeFileSync(path.join(arch, 'a.txt'), 'alpha second\n');
  const reg2 = await run(['reg', '.']);
  if (reg2.code !== 0) return finish(1, 'FAIL: second inv reg: ' + reg2.out);

  // --- log filters -------------------------------------------------------
  const log = await run(['log', '-oneline']);
  if (log.code !== 0 || !/@1 /.test(log.out) || !/@2 /.test(log.out))
    return finish(1, 'FAIL: log did not list both snapshots: ' + log.out);

  const sinceSeq = await run(['log', '-oneline', '-since', '@2']);
  if (sinceSeq.code !== 0 || /@1 /.test(sinceSeq.out) || !/@2 /.test(sinceSeq.out))
    return finish(1, 'FAIL: log -since @2: ' + sinceSeq.out);

  const untilSeq = await run(['log', '-oneline', '-until', '@1']);
  if (untilSeq.code !== 0 || !/@1 /.test(untilSeq.out) || /@2 /.test(untilSeq.out))
    return finish(1, 'FAIL: log -until @1: ' + untilSeq.out);

  const today = new Date().toISOString().slice(0, 10);
  const sinceDate = await run(['log', '-oneline', '-since', today]);
  if (sinceDate.code !== 0 || !/@2 /.test(sinceDate.out))
    return finish(1, 'FAIL: log -since <today>: ' + sinceDate.out);

  const grepMiss = await run(['log', '-oneline', '-grep', 'zzz-no-such-message']);
  if (grepMiss.code !== 0 || /@[0-9]/.test(grepMiss.out))
    return finish(1, 'FAIL: log -grep should match nothing: ' + grepMiss.out);

  // 1.12.0: -path keeps only the snapshots that touched matching paths. @2
  // changed a.txt only, so a filter on sub/b.txt must leave @1 alone.
  const pathHit = await run(['log', '-oneline', '-path', 'a.txt']);
  if (pathHit.code !== 0 || !/@2 /.test(pathHit.out) || !/@1 /.test(pathHit.out))
    return finish(1, 'FAIL: log -path a.txt: ' + pathHit.out);
  const pathMiss = await run(['log', '-oneline', '-path', 'sub/b.txt']);
  if (pathMiss.code !== 0 || !/@1 /.test(pathMiss.out) || /@2 /.test(pathMiss.out))
    return finish(1, 'FAIL: log -path sub/b.txt should only show @1: ' + pathMiss.out);
  const pathGlob = await run(['log', '-oneline', '-path', 'sub/*']);
  if (pathGlob.code !== 0 || !/@1 /.test(pathGlob.out) || /@2 /.test(pathGlob.out))
    return finish(1, 'FAIL: log -path sub/*: ' + pathGlob.out);
  const pathJson = await run(['log', '-json', '-path', 'a.txt']);
  let pathDoc;
  try { pathDoc = JSON.parse(pathJson.out); } catch (e) { return finish(1, 'FAIL: log -path -json is not JSON'); }
  if (!Array.isArray(pathDoc) || pathDoc.length !== 2 || pathDoc[0].seq !== 2)
    return finish(1, 'FAIL: log -path -json: ' + pathJson.out.slice(0, 200));

  // 2.15.0: -graph marks where another branch shares this branch's tree.
  if ((await run(['reg', '-branch', '/branches/side', '.'])).code !== 0)
    return finish(1, 'FAIL: seeding the side branch');
  const graph = await run(['log', '-graph']);
  if (graph.code !== 0 || !graph.out.includes('|\\_ /branches/side @1'))
    return finish(1, 'FAIL: log -graph did not mark the fork: ' + graph.out);

  // 2.16.0: -all is one row per branch, head snapshot plus fork point. The
  // archive's own branch is /<dirname> (default_branch), main only holds init.
  const archBranch = '/' + path.basename(arch);
  const graphAll = await run(['log', '-graph', '-all']);
  if (graphAll.code !== 0 || !/^main\s+@1 /m.test(graphAll.out) ||
      !graphAll.out.includes('\\_ side') ||
      !graphAll.out.includes('forked from /' + path.basename(arch) + ' @2'))
    return finish(1, 'FAIL: log -graph -all: ' + graphAll.out);
  const graphAllJson = await run(['log', '-all', '-json']);
  let allDoc;
  try { allDoc = JSON.parse(graphAllJson.out); } catch (e) { return finish(1, 'FAIL: log -all -json is not JSON'); }
  const sideRow = Array.isArray(allDoc) ? allDoc.find((r) => r.branch === '/branches/side') : null;
  if (!sideRow || !sideRow.forked_from || sideRow.forked_from.branch !== archBranch ||
      sideRow.forked_from.seq !== 2 || sideRow.forked_from.root_seq !== 1)
    return finish(1, 'FAIL: log -all -json fork: ' + graphAllJson.out.slice(0, 300));

  // 2.17.0: -topo merges every branch into one timeline with a gutter: a
  // branch's snapshots sit in its own column, the fork draws a corner.
  const topo = await run(['log', '-all', '-topo']);
  if (topo.code !== 0 || !/^o +main +@1 /m.test(topo.out) ||
      !/\u256e/.test(topo.out) || topo.out.split('\n').filter(Boolean).length !== 4)
    return finish(1, 'FAIL: log -all -topo: ' + topo.out);
  const topoJson = await run(['log', '-all', '-topo', '-json']);
  let topoDoc;
  try { topoDoc = JSON.parse(topoJson.out); } catch (e) { return finish(1, 'FAIL: log -all -topo -json is not JSON'); }
  if (!Array.isArray(topoDoc) || topoDoc.length !== 4 ||
      !topoDoc.every((r, i) => i === 0 || topoDoc[i - 1].time <= r.time))
    return finish(1, 'FAIL: log -all -topo -json order: ' + topoJson.out.slice(0, 200));

  // 2.18.0: -topo honours -grep, -since and -n; the gutter is rebuilt from the
  // rows that survive the filter.
  const topoGrep = await run(['log', '-all', '-topo', '-grep', 'register']);
  if (topoGrep.code !== 0 || topoGrep.out.split('\n').filter(Boolean).length !== 3 ||
      /init/.test(topoGrep.out))
    return finish(1, 'FAIL: log -all -topo -grep: ' + topoGrep.out);
  const topoLimit = await run(['log', '-all', '-topo', '-n', '2']);
  if (topoLimit.code !== 0 || topoLimit.out.split('\n').filter(Boolean).length !== 2)
    return finish(1, 'FAIL: log -all -topo -n 2: ' + topoLimit.out);
  const topoSince = await run(['log', '-all', '-topo', '-since', '@2']);
  if (topoSince.code !== 0 || /@1 /.test(topoSince.out) || !/@2 /.test(topoSince.out))
    return finish(1, 'FAIL: log -all -topo -since @2: ' + topoSince.out);

  const grepHit = await run(['log', '-oneline', '-grep', 'register']);
  if (grepHit.code !== 0 || !/@1 /.test(grepHit.out) || !/@2 /.test(grepHit.out))
    return finish(1, 'FAIL: log -grep register: ' + grepHit.out);

  // --- export -----------------------------------------------------------
  const noSeq = await run(['export']);
  if (noSeq.code === 0) return finish(1, 'FAIL: export without a sequence succeeded');

  const exp = await run(['export', '@1', out1]);
  if (exp.code !== 0) return finish(1, 'FAIL: inv export @1: ' + exp.out);
  if (!fs.existsSync(path.join(out1, 'a.txt')) || !fs.existsSync(path.join(out1, 'sub', 'b.txt')))
    return finish(1, 'FAIL: export did not write the snapshot tree: ' + exp.out);
  const first = fs.readFileSync(path.join(out1, 'a.txt'), 'utf8');
  if (first !== 'alpha\n')
    return finish(1, 'FAIL: export wrote the wrong revision: ' + JSON.stringify(first));

  const again = await run(['export', '@1', out1]);
  if (again.code === 0 || !/already has files/.test(again.out))
    return finish(1, 'FAIL: export into a used directory did not need -force: ' + again.out);

  const forced = await run(['export', '@2', out1, '-force']);
  if (forced.code !== 0) return finish(1, 'FAIL: export -force: ' + forced.out);
  const second = fs.readFileSync(path.join(out1, 'a.txt'), 'utf8');
  if (second !== 'alpha second\n')
    return finish(1, 'FAIL: export -force wrote the wrong revision: ' + JSON.stringify(second));

  const badSeq = await run(['export', '@99', out1, '-force']);
  if (badSeq.code === 0) return finish(1, 'FAIL: export of a missing snapshot succeeded');

  const badOpt = await run(['export', '@1', out1, '-bogus']);
  if (badOpt.code === 0 || !/Unknown option|不支持选项/.test(badOpt.out))
    return finish(1, 'FAIL: export accepted an unknown option: ' + badOpt.out);

  // --- whoami -----------------------------------------------------------
  const who = await run(['whoami']);
  if (who.code !== 1 || !/Not signed in|尚未登录/i.test(who.out))
    return finish(1, 'FAIL: whoami with no credential (exit ' + who.code + '): ' + who.out);

  const whoJson = await run(['whoami', '-json']);
  if (whoJson.code !== 1 || !/"signed_in":\s*false/.test(whoJson.out))
    return finish(1, 'FAIL: whoami -json: ' + whoJson.out);

  finish(0, 'PASS: inv export / log filters / whoami behave');
})();

setTimeout(() => finish(1, 'FAIL: timed out'), 90000);
