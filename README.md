# inv — Infinity Version Control System

`inv` is a command-line, integrated version control system built as a thin **shell** over a
large native **kernel** named **Vanadium**.

* Shell: Rust (`inv.exe`) — argument dispatch, terminal rendering, \r progress animation, Ctrl+C.
* Kernel: C++20 (`vanadium.dll`) — content-addressed store, branch tree, delta engine, archive
  types (`full` / `nodeonly` / `least`), SHA256 + CRC64 verification, HTTP(S) client, GitHub
  release protocol, i18n (en / zh-cn / tr-cn / am-en), settings.
* Kernel sidecars: Java (`vanadium-report.jar`) — archive reports and audits, bundled with a
  `jlink` runtime so the installer needs no system JRE.

Installer: NSIS (`inv-setup-<version>.exe`).

**1.0** is the first release with a stability promise: the command surface in
`docs/commands.md`, the archive format in `docs/format.md` and the kernel ABI
(`vanadium-abi-1`) are frozen for the 1.x line. Archives written by 1.0 are
readable by every later 1.x build, and the CLI will not silently repurpose an
existing flag.

## Repositories

| Repository | Contents | Releases |
| --- | --- | --- |
| [`zssx-2026/INV`](https://github.com/zssx-2026/INV) | this CLI (shell + commands + docs) | every `inv` release, `inv update` reads it |
| [`zssx-2026/Vanadium`](https://github.com/zssx-2026/Vanadium) | the kernel source (mirror of this tree) | none — the kernel is not a product here |
| `zssx-2026/backup` (private) | archive of every artifact | full history |
| [`gitee.com/zssx2026/Vanadium`](https://gitee.com/zssx2026/Vanadium) | mainland mirror | mirror releases |

`inv` is the installed product; Vanadium is the kernel it loads. They used to
publish under one name, which is why 1.4–1.6 releases were rebuilt on INV.

## Signing in

`inv login` signs in with an Infinity account and stores the credential used for
remote operations:

```powershell
inv login                 # open the Infinity.Inc sign-in page
inv login -status         # show the current sign-in
inv login -logout         # sign out (forget the stored credential)
inv login -token <pat>    # store a token by hand (e.g. a GitHub PAT)
inv login -token -        # read the token from stdin (keeps it out of history)
inv login -force          # re-authorize even when a credential exists
inv login -page ologin    # use /login/ instead of /login/oauth/
inv login -logout -all    # sign out of every stored host
inv login -infinity <url> # point at another Infinity.Inc deployment
inv whoami                # print the account this machine is signed in as
```

`inv login -token -` reads the secret from stdin and `INV_TOKEN` supplies it for
unattended runs, so tokens never appear in the process list or shell history.
Re-running `inv login` with a credential present is a no-op that names the
current account; `-force` re-opens the browser. `inv remote` and `inv doctor`
print the stored sign-ins.

The maintained Infinity.Inc site is serverless (GitHub Pages at
`infinity-studio-craft.github.io`). `inv login` opens its `/login/oauth` page with
a loopback callback (`http://127.0.0.1:<port>/callback`); once the user approves,
the identity returns to the callback and is saved. Credentials live in
`%APPDATA%\inv\credentials.json`, keyed by host; the GitHub remote uses the same
store via `-token`. `inv login -h`-style help lists the options.

## Snapshots

```powershell
inv snapshot -m "release candidate"   # commit the working tree with a message
inv status -json                     # the change set as one JSON object
```

```powershell
inv log -oneline                                  # newest first
inv log -since @12 -grep "release"                # sequence / message filter
inv log -since 2026-12-19 -until 2026-12-20       # a bare date covers the day
inv export @12 ../snapshots/repo-12               # write a snapshot to a directory
inv export @12 -force                             # into a directory that has files
inv export @12 release-12.tar -tar                # one ustar file instead

inv tag v1.0 @12                                  # label a snapshot
inv tag                                           # list the branch's tags
inv tag mine -force @13                           # move an existing tag
inv tag -d v1.0                                   # delete it
inv log -oneline -tags                            # show tags next to snapshots
```

```powershell
inv diff @12 @13                  # two snapshots instead of the working tree
inv diff @12 @13 -name-only       # just the paths
inv diff @12 @13 -path "src/*"    # limit the comparison
inv restore config.toml @12       # put one file back from a snapshot
inv restore "src/*.h" -dry-run    # report first, write nothing

inv blame src/main.cpp            # which snapshot last touched each line
inv blame src/main.cpp @12 -json  # the same attribution, machine-readable
```

```powershell
inv grep "TODO"                   # search the text of every stored file
inv grep -i -path "src/*" "panic" # scope and ignore case
inv grep -json "fn main"          # path:line/text objects for scripts
```

```powershell
inv merge feat                    # three-way merge a branch into this one
inv merge feat -dry-run           # report the merge and write nothing
inv merge feat -message "take the parser work"   # name the merge snapshot
```

Files only one side touched are taken whole; files both sides touched are merged
line by line, and overlapping regions get `<<<<<<<` / `=======` / `>>>>>>>`
markers with the merge reported as a conflict (exit 1) until you resolve them.

## Ignoring files

```powershell
inv ignore build        # add a rule (any path segment named "build")
inv ignore *.log        # globs work
inv ignore !kept.log    # re-include one path
inv ignore -d *.log     # delete a rule
inv ignore              # list the rules (.invignore at the archive root)
```

`status`, `diff` and `add`/`reg` skip ignored paths, and an ignored folder never
shows up as deleted.

`inv export` reads the branch the environment is bound to (then
`/<archive name>`, then `/`) and never moves the branch head; `inv rb` is the
in-place variant that does.

## Layout

| Path | Contents |
| --- | --- |
| `include/vanadium` | C ABI and internal headers |
| `src/core` | hand-written kernel: json, hashing, LZ4, store, archive, delta, commands |
| `src/gen` | generated kernel code (Unicode tables, catalogs, protocol codecs, self-test vectors) |
| `shell` | Rust shell |
| `java` | Java sidecar modules |
| `schema` | single source of truth for generated code |
| `tools/codegen` | generator for `src/gen` |
| `installer` | NSIS script |
| `tests` | acceptance tests |

## Build

```powershell
pwsh tools/build.ps1 -Configuration Release
```

Outputs land in `dist/`.
