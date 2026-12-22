import { execSync } from 'child_process';
import fs from 'fs';

const REPO = 'D:/dev/Infinity File Version Control System';
const TOKEN = execSync('powershell -NoProfile -Command "[Environment]::GetEnvironmentVariable(\'gittoken_zssx-2026_1\')"').toString().trim();
const GT = execSync('powershell -NoProfile -Command "[Environment]::GetEnvironmentVariable(\'gitee_zssx-1\')"').toString().trim();
const WORK = 'C:/Users/REDMI/.capy/work';
const WORK_UNIX = '/c/Users/REDMI/.capy/work';
const PATH_ENV = 'D:/tmp/mingw/tc93/mingw64/bin;C:/Users/REDMI/AppData/Local/Programs/Python/Python312/Scripts;' + process.env.PATH;

const versions = JSON.parse(process.argv[2] || '[]');

const sh = (cmd, opts = {}) =>
  execSync(cmd, { cwd: REPO, stdio: 'pipe', env: { ...process.env, PATH: PATH_ENV }, ...opts }).toString();

const step = (msg) => console.log('[' + new Date().toISOString().slice(11, 19) + '] ' + msg);

try {
  for (const v of versions) {
    const { tag, commit, version } = v;
    step(`${tag}: building from ${commit}`);
    try {
      sh('git checkout -q -- .');
      fs.rmSync(`${REPO}/build/rel`, { recursive: true, force: true });
      sh(`git checkout -q ${commit}`);
      sh('node tools/fix-build-old.mjs');
      sh('python tools/codegen/gen.py');
      sh('cmake -S . -B build/rel -G "MinGW Makefiles" -DCMAKE_BUILD_TYPE=Release ' +
         '-DCMAKE_C_COMPILER=D:/tmp/mingw/tc93/mingw64/bin/gcc.exe ' +
         '-DCMAKE_CXX_COMPILER=D:/tmp/mingw/tc93/mingw64/bin/g++.exe', { timeout: 300000 });
      sh('cmake --build build/rel --target vanadium -j 4', { timeout: 1800000 });
      const dll = sh('ls build/rel/vanadium.dll').trim();
      // Verify the freshly built kernel really is this version before packaging.
      {
        const probe = 'D:/tmp/vcheck';
        fs.rmSync(probe, { recursive: true, force: true });
        fs.mkdirSync(probe + '/core', { recursive: true });
        fs.copyFileSync(`${REPO}/${dll}`, probe + '/core/vanadium.dll');
        fs.copyFileSync(`${REPO}/dist/inv.exe`, probe + '/inv.exe');
        const out = execSync('"' + probe + '/inv.exe" version', { env: { ...process.env, PATH: PATH_ENV } }).toString();
        const m = out.match(/vanadium ([0-9.]+)/);
        console.log(`${tag}: kernel reports vanadium ${m ? m[1] : "?"}`);
        if (!m || m[1] !== version) throw new Error(`kernel version ${m ? m[1] : "?"} != ${version}`);
      }
      fs.mkdirSync(`${REPO}/dist`, { recursive: true });
      fs.copyFileSync(`${REPO}/${dll}`, `${REPO}/dist/vanadium.dll`);
      if (!fs.existsSync(`${REPO}/dist/docs`)) {
        if (fs.existsSync(`${REPO}/docs`)) fs.cpSync(`${REPO}/docs`, `${REPO}/dist/docs`, { recursive: true });
      }
      if (!fs.existsSync(`${REPO}/dist/data`)) fs.cpSync(`${REPO}/data`, `${REPO}/dist/data`, { recursive: true });
      if (!fs.existsSync(`${REPO}/dist/java/runtime`)) {
        if (fs.existsSync(`${REPO}/java/runtime`)) fs.cpSync(`${REPO}/java/runtime`, `${REPO}/dist/java/runtime`, { recursive: true });
      }
      sh(`powershell -NoProfile -ExecutionPolicy Bypass -File installer/build.ps1 -Version ${version}`, { timeout: 900000 });
      const setupPath = `${REPO}/dist/inv-setup-${version}.exe`;
      if (!fs.existsSync(setupPath)) throw new Error('installer missing');
      const tarPath = `${WORK_UNIX}/inv-workspace-${version}.tar.gz`;
      sh(`tar czf "${tarPath}" --exclude=.git --exclude=build --exclude=dist --exclude=reports --exclude=java .`);
      const body = sh('git log -1 --pretty=%B').trim().split('\n').slice(0, 12).join('\n');
      const relEnv = {
        ...process.env,
        PATH: PATH_ENV,
        TAG: tag,
        NAME: `inv ${version}`,
        BODY: body,
        FILES: `${setupPath};${tarPath.replace('/c/', 'C:/')}`,
        REPO: 'zssx-2026/INV',
        GH_TOKEN: TOKEN,
      };
      step(`${tag}: publishing`);
      const out = execSync(`node "${WORK}/create_release.mjs"`, { cwd: REPO, env: relEnv, timeout: 900000 }).toString();
      console.log(out.split('\n').filter((l) => l.startsWith('gh')).join('\n'));
    } catch (e) {
      console.log(`${tag}: FAILED ${String(e.message).slice(0, 300)}`);
    }
  }
} finally {
  try { sh('git checkout -q -- .'); sh('git checkout -q main'); } catch (e) { console.log('checkout main failed'); }
  try { fs.rmSync(`${REPO}/build/rel`, { recursive: true, force: true }); } catch (e) {}
  step('done, back on main');
}
