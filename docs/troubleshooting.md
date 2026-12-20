# inv — troubleshooting

Symptom first, cause second, fix third. Every command below is safe: nothing in
this file deletes history, and the ones that touch an archive (`gc`,
`compact`) are marked.

---

## "Not an inv archive"

```
[error] Not an inv archive: D:\work\project
```

The current directory (or the one given as a positional) has no `.inv/`, and no
parent directory has one either.

1. `inv init` here if this folder should become an archive.
2. Otherwise `cd` into the archive, or pass its path: `inv status D:\work\archive`.
3. If the folder *had* an archive, check that `.inv/` still exists — a
   `git clean -xdf` or a "delete hidden files" action removes it.

## "no branch" / "no snapshot"

```
[error] The branch does not exist: /docs
[error] The snapshot does not exist: /docs@4
```

Branch paths are canonical and start with `/`. `inv list` shows the real names
(they mirror the directory tree). Sequence numbers are dense per branch and
start at 1; `inv log -oneline` lists what exists. `@0` is not a snapshot.

## `status` reports nothing although files changed

In order:

1. **The files are ignored.** `inv ignore` lists the rules; `.invignore` at the
   archive root is the only file read.
2. **You are looking at another branch.** `status` and `diff` compare against
   the branch the environment is bound to, then `/<archive name>`, then `/`.
   `inv active` shows the binding; `inv log -branch /<name>` shows its history.
3. **Only the mtime moved.** A file with identical content is not a change;
   `inv` compares content hashes, not timestamps.

## `status` says a folder was deleted

An ignored folder used to be reported as deleted before 0.15.0, because the
diff baseline scanned the disk without the ignore rules. Fixed: the working
scan and the baseline share one filter. If you see it again, check that the
folder is not in the archive but *is* listed by `inv list` of the branch.

## Progress line stays empty or garbled

The status line and the progress bar are drawn by the shell, not the kernel.
Unfilled bar cells are plain spaces (U+0020), the filled ones are `#` (or `█`
with UTF-8 output). If the line looks wrong:

- redirecting output means no progress at all — progress is a terminal feature;
- a terminal that does not understand UTF-8 should run with `-no-color`, or
  with the code page set (`chcp 65001` for UTF-8, `chcp 936` for GBK).

## `inv login` opens a browser but never finishes

The sign-in waits for the redirect to `http://127.0.0.1:<port>/callback`.

1. A firewall that blocks loopback listeners stops the callback: allow
   `inv.exe` to listen on `127.0.0.1`.
2. A browser profile that cannot reach loopback (some corporate policies) has
   the same effect — copy the callback URL into a different browser.
3. `inv login -status` still shows a previous credential; `-force` re-authorizes.
4. For unattended machines use `inv login -token -` with the token on stdin, or
   set `INV_TOKEN`.

## GitHub says "rate limit exceeded"

The token used for the organization hit its hourly API budget. `inv` reports the
response body verbatim. Wait for the window to reset (`/rate_limit` shows the
reset stamp) or authenticate with a token that has budget left. Uploads to the
release asset endpoint (`uploads.github.com`) have their own quota, so a failed
API call does not necessarily mean an upload will fail.

## Push or pull fails with "Connection was reset"

The transport retries twice by default. On a link that drops during the TLS
handshake, raise the phases:

```powershell
set INV_HTTP_CONNECT_MS=180000
set INV_HTTP_RESOLVE_MS=30000
inv push https://github.com/owner/repo
```

A reset in the middle of a large body is different: check the repository's
`git push` limit (GitHub: 2 GB per pack, 100 MB per file) and prefer
`inv push` of the archive pack over a raw directory copy.

## `inv download` stops at 99% or fails verification

1. `-sha256 <hex>` is compared case-insensitively; a mismatch means the bytes on
   the wire were not the bytes you expected — retry, then check for a proxy that
   rewrites content.
2. Segment sizes shrink automatically on retries; `-threads 1` isolates whether
   parallel ranges are the problem.
3. The finished file is hashed in one streaming pass, so a disk that fills up
   mid-verify shows up as a read error, not a mismatch.

## Installer refuses to run, or the kernel cannot be loaded

- `core/vanadium.dll` lives in its own directory: the shell loads it from
  `<install>\core\`, never from the working directory. Copying `inv.exe`
  somewhere else without `core\` produces
  `failed to load kernel module`.
- A pre-0.6 install had the DLL next to the executable. Uninstall the old
  version first; mixing the two layouts makes the loader pick the wrong file.
- `Program Files` installs need elevation for the copy; the default per-user
  install (`%LOCALAPPDATA%\Programs\Infinity\inv`) does not.

## "Permission denied" on `.inv/core` or on the installed DLL

An installed kernel that is held open by another process cannot be replaced.
Close other `inv` windows, or install side by side: the installer's per-user
directory does not require elevation.

## `inv gc` deleted something I wanted

`gc` deletes objects no snapshot references. Content that only existed in the
working tree was never stored, so it cannot be recovered from the archive — use
`inv add` before `gc` if a folder matters. Recovery from history is possible for
anything a snapshot references: `inv export @<n> <dir>`.

## `inv compact` made the archive bigger

Level 0 stores bytes verbatim when that is smaller than the compressed form, so a
tiny file can grow by a few bytes when later recompressed at a higher level.
`inv report` shows the before/after footprint. Run `inv gc` afterwards to drop
the objects that were rewritten.

## Tests fail locally but CI is green

Every test builds its own `%TEMP%` archive and its own `%APPDATA%`, so a run is
independent of your real settings. The usual local causes are:

- a stale `dist/inv.exe` (tests use `dist/inv.exe`, not the built DLL): rebuild
  and copy `core/vanadium.dll`;
- an antivirus holding the freshly built executable for a few seconds;
- a proxy set in the environment that the stub HTTP server in
  `tests/login-*.js` cannot pass through.

## The build fails with "bits/version.h: No such file or directory"

The MinGW-w64 toolchain that CMake points at is gone or incomplete. This machine
uses the WinGet package `BrechtSanders.WinLibs.POSIX.UCRT`, linked as
`%USERPROFILE%\mingw64`: if that directory has `bin\mingw32-make.exe` but no
`bin\g++.exe` and an empty `include\c++`, a cleanup removed the compiler.

1. Reinstall through WinGet:

   ```powershell
   winget install --id BrechtSanders.WinLibs.POSIX.UCRT --accept-package-agreements --accept-source-agreements
   ```

2. If the WinGet download times out (GitHub over a slow link), fetch the same
   zip through a mirror and unpack it over the link target:

   ```bash
   ASSET=https://github.com/brechtsanders/winlibs_mingw/releases/download/16.2.0posix-23.1.3-14.0.0-ucrt-r3/winlibs-x86_64-posix-seh-gcc-16.2.0-mingw-w64ucrt-14.0.0-r3.zip
   curl -L -C - -o winlibs.zip "https://gh-proxy.com/$ASSET"
   ```

   `-C -` resumes the transfer, so a link that drops every few minutes still
   finishes; unpack the zip over the `%USERPROFILE%\mingw64` link target.

3. A truncated object file (`error reading …obj: file truncated`) or a missing
   header is also what two `cmake --build` runs against the same build directory
   look like: kill the stray `mingw32-make.exe` and `cc1plus.exe`, delete
   `build/cmake/CMakeFiles/vd_gen.dir`, `build/cmake/CMakeFiles/vd_commands.dir`
   and `build/cmake/src/gen`, then build once.

## Collecting a diagnosis

```powershell
inv version
inv info
inv doctor
inv report
inv self-test
```

`inv doctor` prints one row per subsystem (environment, settings, sign-in,
archive, transport), and `inv report` writes a JSON snapshot of the archive that
can be attached to a report without leaking a token.
