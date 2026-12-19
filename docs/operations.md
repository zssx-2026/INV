# inv — operations

Everything needed to install, configure, script and uninstall `inv`.

---

## 1. Install

```powershell
inv-setup-<version>.exe            # wizard (per-user by default)
inv-setup-<version>.exe /S         # silent
inv-setup-<version>.exe /S /D=C:\Programs\Infinity\inv
```

The installer:

- copies the payload into the install directory with executables and the kernel
  DLL in **separate** directories (`inv.exe`, `update.exe` in the root,
  `core/vanadium.dll` beside them);
- verifies every file against `payload_verify.nsh` (size + SHA-256) after
  copying;
- adds the install directory to the user `PATH`;
- writes an uninstall entry, so `Settings → Apps` and `/S` uninstall work.

Uninstall removes the directory, the registry entry and the `PATH` entry it
added. A silent uninstall of a directory that was never installed exits 0.

## 2. First run

```powershell
cd D:\work\project
inv init                       # create the archive here
inv add .                      # snapshot the working tree
inv status                     # what changed since that snapshot
inv login                      # sign in with an Infinity account
inv push https://github.com/<owner>/<repo>   # publish the archive pack
```

`inv init` writes `.inv/`; `inv add` registers the folder as a branch and
commits the first snapshot. Nothing leaves the machine until an explicit
`push`, `release` or `download`.

## 3. Environment variables

| Variable | Read by | Meaning |
| --- | --- | --- |
| `INV_TOKEN` | kernel | token for unattended runs; keeps the secret out of the process list |
| `INV_REGION` | kernel | region hint sent with remote requests |
| `INV_HTTP_RESOLVE_MS` | kernel transport | DNS phase timeout, default 15000, clamped to `[1000, 600000]` |
| `INV_HTTP_CONNECT_MS` | kernel transport | TCP/TLS handshake timeout, default 60000, clamped to `[1000, 600000]` |
| `INV_HTTP_LIMIT_BPS` | kernel transport | bandwidth cap in bytes per second for segmented transfers |
| `INV_TLS_DEBUG` | kernel transport | print the TLS handshake trace |
| `INV_HOME` | shell | override the program-data root (default `%APPDATA%\inv`) |
| `INV_SHELL_VT` / `INV_SHELL_ASCII` | shell | force (or disable) the terminal's VT/UTF-8 mode |
| `INV_SHELL_VERBOSE` | shell | print the shell's own diagnostics |

Raise the handshake timeouts on a weak mobile link before reaching for anything
else: `set INV_HTTP_CONNECT_MS=180000`.

## 4. Settings

`inv set` reads and writes the persistent settings file
(`%APPDATA%\inv\settings.json`):

```powershell
inv set                        # list every setting with its current value
inv set lang zh-cn             # interface language
inv set data_path D:\invdata   # move the program data root
inv set temp_path D:\invtmp    # move the cache root
inv set -unset lang            # remove a setting, fall back to the default
```

`url_<name>` settings are remote bindings that `inv remote` lists and `inv edit
url_<name> <url>` updates; `inv edit token <host>` replaces a stored token.

## 5. Profiles

A profile is a named bundle of settings plus its own data root, useful when the
same machine works against several archives or accounts:

```powershell
inv profile                    # list profiles, mark the active one
inv profile add work           # create a profile
inv profile remove work
inv profile reset work         # reset to defaults
```

## 6. Accounts and credentials

| Item | Location |
| --- | --- |
| credentials | `%APPDATA%\inv\credentials.json` (host → `{user, token, saved_at}`) |
| settings | `%APPDATA%\inv\settings.json` |
| active environment | `%APPDATA%\inv\active.json` |
| cache | `%TEMP%` (or `temp_path`) |

```powershell
inv login                      # browser sign-in (Infinity account)
inv login -status              # every stored sign-in, Infinity first
inv whoami                     # just the Infinity account (exit 1 when signed out)
inv login -logout              # forget the Infinity credential
inv login -logout -all         # forget every host
inv login -token -             # paste a token on stdin
```

`inv login -status` warns once a credential is 30 days old
(`Credential for <host> is N days old; run inv login -force to renew`).

Credentials are never printed. A token only ever appears on stdin or in the
environment, never on the command line of a running process.

## 7. Scripting

```powershell
inv status -json | ConvertFrom-Json
inv whoami -json
inv log -oneline -n 5
inv export @3 ..\snapshots\v3 -force
```

Exit codes: `0` success, `1` a handled failure (including "not signed in" from
`login -status`/`whoami`), `2`–`99` a specific error code reported by
`[error] …`, `130` cancelled by the user. Every command rejects unknown options
and extra positionals instead of guessing.

`inv prompt` prints the prefix a shell prompt can concatenate (`[name] `,
nothing when no environment is active); `inv shell-init powershell|bash|cmd`
prints the hook that does that for a given shell.

## 8. Long transfers

```powershell
inv download https://host/file.iso -threads 4 -sha256 <hex>
inv pull https://github.com/owner/repo
```

`-threads` accepts 1–16 parallel range connections. `download` verifies the
finished file against `-sha256`/`-crc64` when given, prints both digests
otherwise, and unpacks `IVPK1` packs automatically. Interrupting is safe: the
partial file stays on disk and the next run starts from scratch rather than
trusting a half download.

## 9. Housekeeping

| Command | Effect |
| --- | --- |
| `inv verify` | re-hash every object and snapshot; report bad ones |
| `inv gc` | delete objects no snapshot references |
| `inv compact <path> -level N` | recompress objects at level 0–9 |
| `inv report` | write a JSON report of the archive |
| `inv doctor` | diagnose environment, settings, credentials and archive health |
| `inv self-test` | run the generated vectors and the crypto invariants |

Run `inv gc` after `inv compact` if you want the old, larger objects gone; `gc`
only keeps what the snapshots reference.

## 10. Disk layout on the machine

| Path | Contents |
| --- | --- |
| `<install>\inv.exe` | shell |
| `<install>\core\vanadium.dll` | kernel |
| `<install>\docs\` | this documentation |
| `<install>\java\` | optional report sidecar |
| `<install>\web\pages\` | archive browser pages |
| `<install>\data\` | payload data |
| `%APPDATA%\inv\` | settings, credentials, active environment |
| `<workspace>\.inv\` | the archive |
