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

  // 1.11.0: blame and patch over HTTP. a.txt gained a line after @1, so line 1
  // still belongs to @1 and line 2 is the working-tree change.
  const blameDoc = await get('/api/blame?path=a.txt');
  if (blameDoc.status !== 200) return finish(1, 'FAIL: /api/blame status ' + blameDoc.status);
  let blame;
  try { blame = JSON.parse(blameDoc.body); } catch (e) { return finish(1, 'FAIL: /api/blame is not JSON'); }
  if (!Array.isArray(blame.lines) || blame.lines.length !== 1 || blame.lines[0].seq !== 1)
    return finish(1, 'FAIL: /api/blame attribution: ' + blameDoc.body.slice(0, 200));

  const blamePage = await get('/blame?path=a.txt');
  if (blamePage.status !== 200 || !/hello/.test(blamePage.body) || !/@1/.test(blamePage.body))
    return finish(1, 'FAIL: /blame page: ' + blamePage.body.slice(0, 200));

  const blameMissing = await get('/api/blame?path=nope.txt');
  if (blameMissing.status !== 404) return finish(1, 'FAIL: /api/blame on a missing path should 404');

  const patchApi = await get('/api/patch');
  if (patchApi.status !== 200 || !/^--- a\/a\.txt$/m.test(patchApi.body) || !/^\+changed$/m.test(patchApi.body))
    return finish(1, 'FAIL: /api/patch: ' + patchApi.body.slice(0, 200));

  // 1.13.0: /compare?from=@a&to=@b diffs two snapshots, not the working tree.
  if ((await run(['reg', '.'])).code !== 0) return finish(1, 'FAIL: commit for the compare page');
  const snapCmp = await get('/compare?from=@1&to=@2&branch=/' + path.basename(arch));
  if (snapCmp.status !== 200 || !/badge">M/.test(snapCmp.body))
    return finish(1, 'FAIL: snapshot compare page: ' + snapCmp.body.slice(0, 200));
  if (!/@1 &rarr; @2/.test(snapCmp.body))
    return finish(1, 'FAIL: snapshot compare page has no range header');
  const cmpBad = await get('/compare?from=@1&to=@99&branch=/' + path.basename(arch));
  if (cmpBad.status !== 200 || !/No snapshot at that sequence/.test(cmpBad.body))
    return finish(1, 'FAIL: missing snapshot on the compare page');

  // 1.12.0: POST /api/restore puts a snapshot version back on disk.
  const restored = await postJson('/api/restore', { path: 'a.txt', seq: 1 });
  if (restored.status !== 200 || !/"ok":true/.test(restored.body))
    return finish(1, 'FAIL: /api/restore: ' + restored.body);
  if (fs.readFileSync(path.join(arch, 'a.txt'), 'utf8') !== 'hello\n')
    return finish(1, 'FAIL: /api/restore wrote the wrong bytes');
  const restoreMissing = await postJson('/api/restore', { path: 'nope.txt', seq: 1 });
  if (restoreMissing.status !== 404) return finish(1, 'FAIL: /api/restore on a missing file should 404');
  const blobPage = await get('/blob?seq=1&path=a.txt');
  if (!/Restore this version/.test(blobPage.body))
    return finish(1, 'FAIL: the blob page has no restore button');

  // 2.0.0: /api/grep searches the stored text of the head snapshot.
  const grepApi = await get('/api/grep?q=hello');
  let grepDoc;
  try { grepDoc = JSON.parse(grepApi.body); } catch (e) { return finish(1, 'FAIL: /api/grep is not JSON'); }
  if (grepApi.status !== 200 || grepDoc.count !== 1 || grepDoc.hits[0].path !== 'a.txt')
    return finish(1, 'FAIL: /api/grep: ' + grepApi.body.slice(0, 200));
  const grepBad = await get('/api/grep?q=%28');
  if (grepBad.status !== 400) return finish(1, 'FAIL: /api/grep should reject a bad pattern');

  // 2.3.0: the conflict panel resolves a real merge conflict from the browser.
  if ((await run(['reg', '-branch', '/branches/feat', '.'])).code !== 0)
    return finish(1, 'FAIL: seeding the feat branch');
  // 2.16.0: /branches draws where each branch forked from. The branch came
  // from the CLI, so the server reloads the archive first.
  const reloaded = await postJson('/api/reload', {});
  if (reloaded.status !== 200) return finish(1, 'FAIL: /api/reload: ' + reloaded.body);
  const branchesPage = await get('/branches');
  if (branchesPage.status !== 200 || !/Forked from/.test(branchesPage.body) ||
      !/@[0-9]/.test(branchesPage.body.slice(branchesPage.body.indexOf('forked from '))))
    return finish(1, 'FAIL: /branches has no fork relation: ' + branchesPage.body.slice(0, 300));
  if (!/href="\/history\?branch=\/branches\/feat"/.test(branchesPage.body) ||
      !/Snapshots/.test(branchesPage.body))
    return finish(1, 'FAIL: /branches has no per-branch history link: ' + branchesPage.body.slice(0, 300));
  const brApi = await get('/api/branches');
  let brDoc;
  try { brDoc = JSON.parse(brApi.body); } catch (e) { return finish(1, 'FAIL: /api/branches is not JSON'); }
  const featRow = Array.isArray(brDoc.branches) ? brDoc.branches.find((b) => b.path === '/branches/feat') : null;
  if (!featRow || !featRow.forked_from || featRow.forked_from.branch !== '/' + path.basename(arch) || featRow.forked_from.seq < 1)
    return finish(1, 'FAIL: /api/branches fork: ' + brApi.body.slice(0, 300));
  // 2.17.0: /history marks the snapshot the other branch forked from.
  // 2.20.0: each branch links to "diff vs main" and /compare?left=&right=
  // renders the cross-branch change table with both pickers.
  const branchesDiff = await get('/branches');
  const diffHref = branchesDiff.body.match(/href="\/compare\?left=[^"]+&right=[^"]+"/);
  if (!diffHref) return finish(1, 'FAIL: /branches has no Diff-vs-main link');
  const branchDiff = await get(diffHref[0].slice(6, -1).replace(/&amp;/g, '&'));
  if (branchDiff.status !== 200 || !/class="badge"/.test(branchDiff.body) ||
      (branchDiff.body.match(/branchpick/g) || []).length !== 2)
    return finish(1, 'FAIL: cross-branch compare page: ' + branchDiff.body.slice(0, 300));
  const histFork = await get('/history');
  if (!/class="forkline"/.test(histFork.body) || !/@[0-9]/.test(histFork.body.slice(histFork.body.indexOf('forkline'))))
    return finish(1, 'FAIL: /history has no fork marker: ' + histFork.body.slice(0, 300));
  fs.writeFileSync(path.join(arch, 'a.txt'), 'theirs\n');
  if ((await run(['reg', '-branch', '/branches/feat', '.'])).code !== 0)
    return finish(1, 'FAIL: feat change');
  fs.writeFileSync(path.join(arch, 'a.txt'), 'mine\n');
  if ((await run(['reg', '.'])).code !== 0) return finish(1, 'FAIL: main change');
  if ((await run(['merge', 'feat'])).code !== 1) return finish(1, 'FAIL: merge did not conflict');
  const conflictsPage = await get('/conflicts');
  if (conflictsPage.status !== 200 || !/Keep mine/.test(conflictsPage.body) ||
      !/1 conflicted file/.test(conflictsPage.body))
    return finish(1, 'FAIL: /conflicts page: ' + conflictsPage.body.slice(0, 200));
  const resolved = await postJson('/api/resolve', { path: 'a.txt', side: 'theirs' });
  if (resolved.status !== 200 || !/"ok":true/.test(resolved.body))
    return finish(1, 'FAIL: /api/resolve: ' + resolved.body);
  const resolvedText = fs.readFileSync(path.join(arch, 'a.txt'), 'utf8');
  if (resolvedText.includes('<<<<<<<') || !resolvedText.includes('theirs'))
    return finish(1, 'FAIL: /api/resolve wrote the wrong side: ' + JSON.stringify(resolvedText));
  const continued = await postJson('/api/merge/continue', {});
  if (continued.status !== 200 || !/"ok":true/.test(continued.body))
    return finish(1, 'FAIL: /api/merge/continue: ' + continued.body);
  const afterMerge = await run(['log', '-oneline']);
  if (!/merge branches\/feat/.test(afterMerge.out))
    return finish(1, 'FAIL: the web merge did not commit: ' + afterMerge.out);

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
