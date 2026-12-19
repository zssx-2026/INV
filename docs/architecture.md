# inv — architecture

`inv` is the command line front end of the Vanadium version control kernel. It
stores an archive in a single hidden directory next to the working tree, talks
to GitHub and Gitee over plain HTTP, and can be driven entirely from a terminal
or from a script.

This document describes how the pieces fit together. It describes the code in
this repository, not an aspiration: every directory, entry point and file name
below can be opened and checked.

---

## 1. Layers

| Layer | Source | Responsibility |
| --- | --- | --- |
| shell | `shell/` (Rust) | terminal interaction: prompt, status dot animation, progress bars, key handling, colour, UTF-8 width |
| kernel | `src/core`, `src/commands` (C++20) | archive store, hashing, compression, transport, every command |
| generated kernel | `src/gen` | Unicode tables, message catalogue, error catalogue, protocol codecs, self-test vectors, command metadata |
| ABI | `include/vanadium/vd.h` | the C surface the shell and any host embed through (`vanadium-abi-1`) |
| sidecar | `java/` | optional report generator (`vanadium-report.jar`) |
| web | `web/pages` | the local archive browser served by `inv serve` |
| schema | `schema/` | single source of truth for everything generated |
| generator | `tools/codegen` | turns `schema/*.json` into `src/gen` |
| installer | `installer/` | NSIS package, per-file manifest verification on install |

The split is deliberate: the kernel never writes to the terminal, and the shell
never touches an archive. The kernel reports events (status, progress, prompt,
error, summary) through the `vd_event` callback; the shell decides how they
look.

```
+-------------------+    vd_event    +-----------------------+
|  shell (Rust)     | <------------- |  kernel (C++20)       |
|  render.rs        |                |  dispatch -> cmd_*    |
|  prompt, bars     | -------------> |  vd_create / vd_cmd   |
+-------------------+  argv, stdin   +-----------------------+
                                            |
                             +--------------+--------------+
                             | Archive      | ObjectStore |
                             | meta/branches| sha256 dirs |
                             +--------------+--------------+
```

## 2. Startup path

1. `dist/inv.exe` is the shell. It parses the global flags it owns (`-no-color`,
   `-quiet`, UTF-8 detection) and loads `core/vanadium.dll` from the directory
   next to the executable — never from the working directory, so a stray DLL in
   a project folder cannot hijack a run.
2. The shell calls `vd_create` with the callback that renders events, then
   `vd_command` with `argv`.
3. `vd::dispatch` (`src/commands/commands.cpp`) resolves the home directory,
   loads `settings.json`, applies `-lang`/`-json`/`-yes`/`-quiet`/`-verbose`,
   validates the command line against the generated command table and calls the
   handler.
4. A handler returns an exit code; a `Failure` exception carries the numeric
   code, the message and an optional detail line, which the shell renders as
   `[error] <message>`.

Argument validation happens in `dispatch`, before any handler runs:

- an unknown option fails with `Unknown option <flag> for <command>` plus
  `Did you mean: …` (edit distance, capped at four candidates);
- too many positionals fails with `Too many arguments for <command> (got N)` and
  the usage line;
- an unknown command fails with the closest command names;
- an option that takes a value consumes the next token, so
  `inv login -page ologin <url>` counts one positional and not two.

Optional arguments keep silent defaults; nothing is invented and nothing is
printed twice.

## 3. The archive

An archive is a directory tree rooted at the workspace, with all of its own
bytes under `.inv/` (layout version 2):

```
<workspace>/
  .inv/
    meta.json            archive name, type, id, created, branches, tags
    <branch-id>.inv      one registration record per workspace registration
    objects/ab/cd/<sha>  content-addressed objects, sha256 hex split 2/2
    branches/<branch-id>/
      head.json          current sequence and snapshot id
      history.jsonl      one snapshot per line, oldest first
  .invignore             optional ignore rules (plain text)
```

`docs/format.md` documents every field. The important properties:

- objects are named by the SHA-256 of their content, so identical files are
  stored once no matter how many snapshots and branches reference them;
- a snapshot is a list of `Entry` records (path, dir flag, size, sha, crc64,
  mtime, mode), so a snapshot is a manifest rather than a tree of copies;
- `history.jsonl` is append-only; `gc` deletes objects no snapshot references,
  `compact` rewrites objects at another compression level, and `rb`/`export`
  never modify history.

### Layout migration

`inv` reads the flat pre-0.6 layout (`meta.json`, `objects/`, `branches/`,
`history.jsonl` straight in the workspace root) and migrates it in place on
first open, printing `Updating archive.` and `Update done.`. The legacy meta
file name `invar.json` is still accepted.

## 4. Object store

`ObjectStore` (`src/core/store.cpp`) is the only writer of `objects/`:

- `put(data)` hashes, and writes the object only when it is new (content
  addressing means the same bytes are never stored twice);
- the compression level is a store setting (`inv compact -level 0..9`): level 0
  stores bytes verbatim when that is smaller, levels 1–9 LZ4-compress;
- `stored_size` reports the on-disk size so `report`, `status` and `doctor` can
  show the real footprint;
- `gc(live)` deletes every object whose hash is not in the live set, and nothing
  else — the live set is computed from the histories, never from the working
  tree.

## 5. Commands

Every command is declared once, in `schema/commands.json`, and generated into:

- the help listing (`inv help`, `inv help <command>`);
- the argument validator (accepted flags per command, positional slot count);
- `docs/commands.md`, the reference in this directory.

A handler lives in `src/commands/commands.cpp` (local archive work) or
`src/commands/remote_cmds.cpp` (network: login, push, pull, clone, release,
download, remote, whoami). `kCommands` maps a name to a handler; aliases point
at the same function (`add` → `cmd_reg`, `min` → `cmd_unreg`).

## 6. Transport

`src/core/remote/` holds the network layer:

- `transport.cpp` — winsock2 + schannel, redirects, retries, per-phase timeouts
  (`INV_HTTP_RESOLVE_MS`, `INV_HTTP_CONNECT_MS`);
- `download.cpp` — segmented downloads (`inv download -threads 1..16`), range
  requests, unpacking of `IVPK1` packs, SHA-256 + CRC-64 verification of the
  finished file;
- `auth.cpp` — the credential store, `%APPDATA%\inv\credentials.json`, keyed by
  host;
- `github.cpp`, `gitee.cpp` — the release APIs used by `push`, `pull`, `clone`,
  `release`.

Sign-in is an Infinity account OAuth flow against the serverless site
(`infinity-studio-craft.github.io`): `inv login` opens
`/login/oauth` with a loopback callback
(`http://127.0.0.1:<ephemeral>/callback`), waits for the approval, and stores
the identity. `-page ologin` uses the other page, `-token` stores a token by
hand, `-token -` and `INV_TOKEN` keep secrets out of the shell history and the
process list. `inv whoami` reads the store back.

## 7. Generated code

`tools/codegen/gen.py` reads `schema/*.json` and writes `src/gen` (about 1.29
million lines):

| Schema | Generates |
| --- | --- |
| `commands.json` | command table, help text, option table for validation |
| `messages.json` | message catalogue in four languages |
| `errors.json` | numeric error texts |
| `http.json` | status codes, header names, MIME types |
| `protocol.json` | field codecs and their self-test vectors |
| `unicode` tables | character width, categories, NFC normalisation |

The generator is deterministic: running it twice produces byte-identical files.
After regeneration a CMake re-configure is required, because the generated
translation units are collected at configure time.

## 8. Self-test

`inv self-test` runs the generated vectors plus hand-written crypto invariants
(SHA-256 of `abc` and of the empty string, CRC-64/XZ of `123456789`, Adler-32,
LZ4 round-trip, base64 round-trip). `inv self-test -export <file>` writes every
generated vector to a Markdown table — `docs/selftest.md` in this repository is
produced that way, so the numbers in it are the numbers the binary runs.

## 8.5 The web surface (`inv serve`)

`inv serve` starts a single-threaded HTTP server over the archive, so the
archive can be browsed and edited from a browser:

| Route | Page |
| --- | --- |
| `/` | repository home: branch picker, file tree, language shares, About |
| `/files/<path>` | file content from the head snapshot; directories list |
| `/assets/<sha>` | raw object bytes |
| `/history` | snapshot list of the current branch |
| `/commit/<id>` | one snapshot with its change set against the parent |
| `/branches` | branch table, create and delete |
| `/tags` | every tag with the snapshot it points at, create and delete |
| `/compare` | working tree versus the branch head (the `inv status` set) |
| `/search?q=` | branches, commit messages and tracked paths |
| `/releases`, `/pull-req`, `/api` | status pages and the endpoint index |

The mutating endpoints are `POST /api/create-branch`, `/api/delete-branch`,
`/api/reload`, `/api/tag` and `/api/untag`; they call the same store API the
CLI uses, so a browser action and a command produce identical archive state.

`-branch <path>` picks the branch the site opens on; without it the server
shows the branch the workspace commits into (`/<archive name>`), then the
first branch with a snapshot, then the root.

## 9. Packaging

`installer/build.ps1` copies the payload into `dist/` and drives NSIS:

- `dist/inv.exe`, `dist/update.exe`, `dist/vanade.exe` — executables;
- `dist/core/vanadium.dll` — the kernel, in its own directory as required
  (executables and DLLs are never stacked in one folder);
- `dist/java/`, `dist/docs/`, `dist/web/pages/`, `dist/data/` — payload folders;
- `installer/payload_verify.nsh` — a manifest of every file with its size and
  hash, used by the installer to verify each file after copying.

`tools/acceptance.ps1` installs the artifact, exercises the CLI end to end and
uninstalls it, reporting `ACCEPTANCE_RESULT=PASS|FAIL`.

## 10. Testing

| Test | What it proves |
| --- | --- |
| `node tests/export-log.js` | `export`, `log -since/-until/-grep`, `whoami` |
| `node tests/tag-tar.js` | `tag`, `log -tags`, `export -tar` (a real ustar file) |
| `node tests/ignore.js` | `.invignore` drives `status`, `add`, `reg` |
| `node tests/login-cred.js` | `login -status/-logout`, stdin and env tokens |
| `node tests/login-e2e.js` | the whole approval flow against a stub site |
| `node tests/active.js` | `active`/`clear`/`prompt`/`shell-init` |
| `powershell tests/installer-static.ps1` | installer script invariants |
| `powershell tests/pe-export-test.ps1` | PE exports of the kernel |
| `powershell tools/acceptance.ps1` | install → CLI → uninstall |

Every test builds its own throwaway archive in `%TEMP%` and its own
`%APPDATA%`, so a run never depends on, or damages, a real archive.
