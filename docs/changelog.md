# Changelog

## 2.20.0 — 2027-01-02

### Cross-branch compare on `inv serve`
- `/compare?left=<branch>&right=<branch>` renders the cross-branch change table
  the 2.19.0 CLI form prints: statuses relative to the left side (`A` only on
  the right, `D` only on the left, `M` differs), sizes, and inline hunks for up
  to 20 changed text files. Both sides are branch pickers, so a browser visitor
  can diff any two branches without a CLI; `?lseq=@n`/`?rseq=@n` pin a specific
  snapshot instead of the head.
- `/branches` links every branch to its "Diff vs main" page
  (`/compare?left=/&right=<branch>`), next to the Delete button.
- The existing `/compare` (working tree) and `/compare?from=@a&to=@b`
  (two snapshots of one branch) forms are unchanged; the new form only applies
  when both `left` and `right` name existing branches.
- Tests: `tests/serve.js` follows the Diff-vs-main link from `/branches` and
  checks the change table and the two pickers.

## 2.19.0 — 2027-01-02

### Cross-branch `inv diff`
- `inv diff <branch> [@seq]` compares the current branch's head snapshot with
  another branch's head (or the given snapshot of it), so the two sides of a
  fork can be inspected without merging:
  ```
  $ inv diff /branches/feat
  M  a.txt  14B
  $ inv diff /branches/feat @1
  M  a.txt  8B
  D  b.txt
  ```
  Statuses are relative to the current branch: `A` exists only on the other
  branch, `D` only here, `M` differs. `-name-only`, `-stat`, `-path <glob>`,
  `-json` (adds `from_branch`/`to_branch`) and `-p` (unified patch of the two
  snapshots) all work in this form.
- `inv diff` keeps its old forms: no argument diffs the working tree, `@a @b`
  diffs two snapshots of one branch.
- New internal helpers `snapshot_changes()` / `print_snapshot_changes()` build
  the change set and the printed rows for the cross-branch form.
- Tests: `tests/merge.js` covers `diff <branch>`, its `-json`, `-p` and `@seq`
  forms against a genuinely diverged branch.

## 2.18.0 — 2027-01-02

### `-topo` filters and per-branch links on `/branches`
- `inv log -all -topo` now honours the ordinary log filters — `-since`, `-until`
  (sequence or date), `-grep`, `-path <glob>` and `-n <N>` (keeps the newest N
  rows of the timeline). The gutter is rebuilt from the rows that survive, so a
  fork whose parent row was filtered out simply starts on its own root row:
  ```
  $ inv log -all -topo -since @2
    o ╮  /f1  @2  861e7e7d6ee6  …  two
    │ o  feat @2  2bcc6c77c3dc  …  feat work
    o  /f1  @3  3554ac28d76f  …  three
  ```
  `-json` applies the same filters, and an empty result prints the usual "no
  snapshots" message instead of an empty timeline.
- `inv serve /branches`: every branch path is a link to its own
  `/history?branch=…`, and the table gained a **Snapshots** column with that
  branch's snapshot count.
- Tests: `export-log` covers `-topo` with `-grep`, `-n` and `-since`;
  `serve` checks the branch history link and the Snapshots column.

## 2.17.0 — 2027-01-02

### `inv log -all -topo`: one timeline for every branch
- `inv log -graph -all -topo` merges every branch's snapshots into one list
  ordered by time, with a gutter column per branch: `o` is that branch's
  snapshot, `│` means the branch is still alive, and a fork draws `─╮` from the
  snapshot column it left to the new branch column:
  ```
  o  main     @1  92a2f4cc30bd  2027-01-02T03:35:32Z  init
    o  /t1      @1  2610e1f24018  2027-01-02T03:35:32Z  first
    o ╮  /t1      @2  f0d09c7e8a43  2027-01-02T03:35:33Z  second
    │ o  feat     @1  f257aab811f0  2027-01-02T03:35:33Z  feat root
    │ o  feat     @2  6ae1412deb3b  2027-01-02T03:35:33Z  feat work
    o ─ ╮  /t1      @3  f4c982e79c5b  2027-01-02T03:35:33Z  third
  ```
  Columns follow branch creation order so a child always sits right of the
  column it forked from. Up to 8 branches get columns; with more, `-all` falls
  back to the one-row-per-branch view. `-json` gives the merged timeline as one
  object per snapshot (`branch`, `name`, `seq`, `id`, `time`, `message`) and
  `-oneline` keeps the short sha.
- `inv serve /history` marks each snapshot another branch forked from with a
  `|\_ /branches/feat @1` line linking to that branch (same shape as
  `inv log -graph`).
- New option `-topo` on `log` (schema, docs, help), plus the small `.forkline`
  style in `web/pages/style.css`.

## 2.16.0 — 2026-12-31

### `inv log -graph -all` and a fork graph in `inv serve`
- `inv log -graph -all` prints one row per branch — the head snapshot and where
  it forked from:
  ```
  main           @1  d9b6c9c5fb49  2026-12-31T12:39:42Z  init
    \_ feat      @2  15a2bd4dedfd  2026-12-31T12:38:11Z  forked from main @4  register
    \_ sub       @1  ff9e4b9a098c  2026-12-31T12:38:12Z  forked from feat @2  register
  ```
  `-oneline` keeps the compact form, and `-json` returns one object per branch
  with a `forked_from` `{branch, seq, root_seq}` object.
- `inv serve` draws the same relation on `/branches`: a "Forked from" column in
  the branch table plus a fork graph where each branch is a row of dots (one per
  snapshot) starting under the parent snapshot it left from:
  ```
  /v1            @4  ●─●─●─●
    \_ feat      @2        ●─●  forked from /v1 @4
      \_ sub     @1          ●  forked from feat @2
  ```
- `/api/branches` adds `forked_from` to every branch that has one.
- Fork detection now attributes a branch to the newest branch that already had
  the same tree, so a branch of a branch names that branch; `inv log -graph` and
  the serve pages share the same `branch_forks()` code path.
- Tests: `tests/export-log.js` covers `log -all` text and JSON, `tests/serve.js`
  covers the `/branches` page and `/api/branches`.

## 2.15.0 — 2026-12-29

### `inv log -graph` and a stricter `cdn -once`
- `inv log -graph` marks where another branch left this one:
  ```
  @2  7bcb82941f09  2026-12-29T12:48:50Z  register
  @1  aed869fb42f1  2026-12-29T12:48:50Z  register
  |\_ /branches/feat @1
  ```
  Branch roots carry no parent pointer in this archive format, so the marker is
  derived from the only honest evidence there is: the other branch's first
  snapshot has the same tree (path → blob sha) as one of this branch's
  snapshots.
- `inv cdn -once` no longer stops after the first finished transfer: it waits
  until every published file has been requested at least once and no
  connection is active.
- `tests/export-log.js` adds the fork marker assertion.

## 2.14.0 — 2026-12-27

### cdn: a session summary for every published file
- When the server stops it lists what actually moved:
  `Summary: big.bin   served   2 time(s), 1.10GB     of 1.10GB` (Chinese:
  `汇总：big.bin  被请求   2 次，1.10GB / 1.10GB`), one line per file that was
  requested at least once. Byte counts come from the same per-file counters the
  live speed line uses, and files nobody asked for are omitted.
- Gitee mirror caught up (`1e37098`), so all three remotes are in step again.

## 2.13.0 — 2026-12-27

### cdn: per-file detail lines and quiet mode
- Each file that is actively moving gets its own line every second:
  `File:[big.bin              ] Speed:[12.34MB/s] Sent:[64.00MB   /818.64MB]`
  (Chinese: `文件：[…] 速度：[…] 已传：[…]`), with fixed-width cells so the
  columns line up with the rest of the console.
- The global `-quiet` flag now silences the cdn banner, the URL table and the
  one-second status lines; errors and the closing summary still appear, so a
  scripted publish stays readable.
- `tests/cdn.js` still passes; the detail and quiet lines were verified by hand
  (quiet keeps `Server starting…`, connection/transfer lines and `Stopped.`).

## 2.12.0 — 2026-12-26

### cdn: per-file live speed, and `-ascii`
- The one-second line now ends with the busiest file's current rate:
  `… Totalup:[0 B] Busiest:[big.bin 978.60KB/s]`. Per-file byte counters are
  kept per tick, so the value is the file's own speed, not the total.
- `-ascii` keeps the console in plain English lines even under `-lang zh-cn`,
  for terminals or log pipelines that can only carry ASCII.
- Measured throughput: 300 MB off loopback in 0.9 s (~330 MB/s), and a
  rate-limited client (`curl --limit-rate 30M`) receives the full file at that
  rate while the tick reports it.

## 2.11.0 — 2026-12-25

### cdn validators and a connection cap
- Every file answer carries `ETag: "<size>-<mtime>"`, and a request with a
  matching `If-None-Match` is answered `304 Not Modified` — browsers can now
  revalidate instead of re-downloading.
- `-maxconn <n>` caps concurrent devices: further connections get
  `503 Service Unavailable` with `Retry-After: 1` and an
  `Error:[503 too many connections]` log line (the slot counter is reserved
  before the handler thread starts, so the cap is exact).
- Fixed the option parser swallowing the value of `-maxconn` / `-logfile` as the
  port number.
- `tests/cdn.js` checks the ETag header and the 304.

## 2.10.0 — 2026-12-25

### cdn at full speed, with a log file and transfer summaries
- Transfers now run at line speed: `TCP_NODELAY` on every accepted socket, a
  1 MB kernel send buffer, and 1 MB read slabs — a 500 MB file comes off
  loopback in about two seconds (~230 MB/s), so a browser download is limited
  by the link, not by the server.
- `-logfile <file>` mirrors every console line (timestamped, bilingual) into a
  file, opened through the wide API so non-ASCII paths work.
- Each finished transfer logs its own summary: `Transfer finished: <name>
  (<bytes> in <sec>s, average <rate>/s)` (Chinese: `传输完成：…`), merged with
  other same-second events.
- The `/blob` page links to `/blame` for the shown snapshot.
- The build toolchain moved to `D:\dev\.tc\wl\mingw64` after `D:\tmp` was
  cleared on this machine.

## 2.9.0 — 2026-12-25

### cdn errors and wildcard adds
- Failed requests are logged as `Error:[404 <path> not found]`, `Error:[401 <path>
  needs the key]` and `Error:[416 bad range for <path>]` (Chinese equivalents in
  the zh console), merged per second like the connection lines.
- `add.path` accepts wildcards (`add.path D:\music\*.wav`), expanding over the
  pattern's own folder, and still reports the counted result.
- `tests/cdn.js` asserts the 404 error line and its merged `[2]` count, and the
  wildcard add.

### Toolchain note
- `D:\tmp` was cleared on this machine, taking the GCC 9.3 toolchain with it;
  the build was restored from a Gitee clone of `mingw64/winlibs` at
  `D:\dev\.tc\wl\mingw64` (same WinLibs 9.3.0-7.0.0-r3 build).

## 2.8.0 — 2026-12-25

### A compact, column-stable cdn console
- Identical events raised inside the same second are merged into one line that
  carries the repeat count (`… has connected … [3]`), so a burst of devices no
  longer floods the terminal; the bucket is flushed with the one-second status
  line and once at shutdown.
- Every text component keeps its screen position: the File URLs table uses fixed
  cells (name 32, id right-aligned in 21) and the header is padded to the same
  widths, and the status line pads its fields (`File status:[normal]`…
  `Connection:[  1]`). Long values are clipped with `...` instead of shifting
  the columns.
- `tests/cdn.js` matches the aligned table, the padded status fields and the
  merged connection lines.

## 2.7.0 — 2026-12-25

### `inv cdn`: a live console, bilingual output, timestamped log
- Every line now carries `[HH:MM:SS]` and follows the active language
  (`-lang zh-cn` switches the whole console): startup prints
  `Server starting...` / `Server is started on <port>.`, then the File URLs
  table (`Filename(Click to copy)  FileID(Click to copy)  URL(Click to copy)`,
  one line per file, long values clipped with `...`), `Page URL(Click to copy):`
  and `Local URL:`.
- Connections log `An device from <ip> has connected to <url>, click [here] to
  stop.`, and a one-second line reports
  `File status:[normal] Download speed:[…] Upload speed:[0 B/s] Connection:[n]`.
- The server reads commands from stdin while it runs:
  `copy.url.filename <name>` / `copy.url.fileid <id>` / `copy.url.all`,
  `copy.fileid.name <name>` / `copy.fileid.all`, `add.path <path>`,
  `del.name <name>` / `del.id <id>`, `refresh.file.status.name|id|all` and
  `refresh.file.data.name|id|all` — each answers with the counted result
  (`1 file(s) is/are added.` / `添加了1个文件。`) and copies land on the Windows
  clipboard.
- Any published path is served under its file name, or by id (`/3` or `?id=3`),
  and `/` is the file table.
- `tests/cdn.js` covers the log shapes in English and Chinese, the download,
  Range, folder listing, 404, password gate and every console command.
- The status line carries the running totals as well:
  `File status:[normal] Download speed:[…] Upload speed:[…] Connection:[n]
  Totaldown:[…] Totalup:[…]`, and `-bind` accepts `localhost`, `lan` or
  `all`; the default `0.0.0.0` advertises the LAN, localhost and wildcard URLs.
- Files under non-ASCII folders (e.g. `D:\丁陈子豪\音乐\x.wav`) are opened through
  the wide-character API: the ANSI stream used before failed to open them, which
  is why a browser showed "unable to download" with only the response headers
  sent.

### `inv stats -path <dir>`
- Narrows the newest-tree file count, stored bytes and largest-file list to one
  folder, so "how big is `src/`" is one command; `-json` gains a `path` field
  and the largest list is scoped with it.
- `tests/stats.js` adds the scoped text and JSON assertions.

## 2.6.0 — 2026-12-25

### `inv stats` — what the archive weighs
- Branch, snapshot and file-entry counts, the object count with what it costs on
  disk, the newest tree's file count and stored bytes, and the five largest
  files. `-json` returns the same as
  `{archive, root, type, branches, snapshots, entries, objects, stored_bytes,
  newest_files, newest_bytes, newest_branch, largest[]}` for dashboards.
- `tests/stats.js` checks both outputs, including that the newest tree counts
  every file of it (the first cut recorded only the snapshot's first entry).
- `tools/push-all.ps1` pushes to INV, Vanadium and Gitee with the tokens that
  already live in `%gittoken_zssx-2026_1%` / `%gitee_zssx-1%`, retrying network
  errors and never opening a login prompt.

## 2.5.0 — 2026-12-25

### `inv revert <@seq>` and a merge line in `status -short`
- `inv revert <@seq>` undoes exactly what that snapshot introduced: the same
  three-way apply with the sides swapped (what `@seq` wrote is "ours", its
  parent is what we want back), so a change that has since drifted still
  reverts cleanly; overlapping edits become conflict markers and exit 1.
  `-branch`, `-message`, `-dry-run` and `-json` behave like the merge flags, and
  a clean revert commits as `revert <branch>@<seq> (<message>)`.
- `inv status -short` now prints `Merging <source> into <target> (N conflicts)`
  when a merge is open, so scripts see it without parsing the long output.
- `tests/revert.js` covers the dry run, two chained reverts, the commit message
  and both error paths; `tests/merge.js` checks the new status line.

## 2.4.0 — 2026-12-25

### `inv cdn` publishes folders and can require a key
- A folder works anywhere a file did: `/` answers a listing page (entries with
  sizes, sub-folders linkable), every file is served under its relative path,
  and a missing path answers 404 instead of dropping the connection.
- `-password <key>` (alias `-token`) gates the whole publish: a request without
  `?k=<key>` gets 401, and the printed Link already carries the key.
- The banner names what was published (`Folder: N entries, listing at /`) and
  the stop line reports the request count alongside the bytes sent.
- `tests/cdn.js` covers the listing page, a nested file, the 404, the 401 and a
  keyed download.

## 2.3.0 — 2026-12-25

### Resolve a merge from the browser
- `/conflicts` reads the pending merge and lists every conflicted file with
  "Keep mine" / "Take theirs" buttons, plus "Commit the merge" and "Abort the
  merge".
- `POST /api/resolve {path, side}` rewrites the file keeping one side of each
  `<<<<<<< / ======= / >>>>>>>` block; `POST /api/merge/continue` and
  `POST /api/merge/abort` drive the same code paths as the CLI flags.
- `tests/serve.js` runs a real conflicting merge, resolves it through the API,
  commits it from the page's endpoint and checks the snapshot message.

## 2.2.0 — 2026-12-25

### `inv cdn <path> [port]` — a file on a link
- Publishes one file over HTTP and prints the three lines the caller asked for:
  `File [<name>] was published.` with its link, `One device from <ip> has
  connected.` per client, and a one-second stats line carrying the transfer
  speed, bytes sent, connected devices, uptime, peak rate and the file's size.
- `Range: bytes=…` answers 206 with the right `Content-Range`, so downloaders and
  players can resume; each device gets its own thread; `-duration <sec>` and
  `-once` stop the server, `-bind <addr>` picks the interface, `-json` prints
  the totals.
- `tests/cdn.js` downloads the whole file (byte-for-byte), checks a range
  request and asserts all four output shapes.

### `inv cherry-pick <@seq>`
- Replays a single snapshot's change onto the current branch through the same
  three-way apply `inv merge` uses: one-sided files are taken whole, two-sided
  files merge by line, overlaps become conflict markers (exit 1, no commit) and
  a clean result commits itself with `cherry-pick <branch>@<seq> (<message>)`.
- `-branch` picks the source, `-target` the destination, `-dry-run` reports,
  `-json` returns the change lists. `tests/cherry-pick.js` covers all of it.

### Install on every release
- `tools/install-local.ps1` installs the whole payload (inv.exe, the kernel DLL,
  docs, data, web pages, the Java runtime) into `%LOCALAPPDATA%\Programs\inv`,
  prepends that directory to the user PATH and leaves `uninstall.ps1` behind —
  no elevation, so no UAC prompt. Every release runs it.
- `installer/build.ps1` now writes the build version into the payload's VERSION
  file, so an installed copy reports the release it came from instead of 0.6.9.

## 2.1.0 — 2026-12-22

### A merge you can stop, resume and undo
- A conflicting `inv merge` now records its state in `<archive>/.inv/merge.json`
  (source, target, ancestor, message, conflicted paths), so the merge survives
  the shell exiting.
- `inv status` says `Merging <source> into <target> — resolve the conflicts, then
  run "inv merge -continue" or "inv merge -abort"`, and `status -json` carries a
  `merge` object with the same facts.
- `inv merge -continue [-message]` refuses while any recorded file still holds
  `<<<<<<<` markers (listing them, exit 1) and otherwise commits the resolved
  tree, defaulting to the message recorded when the merge started.
- `inv merge -abort` restores the target branch's head over the working tree and
  drops the state, so a merge you regret leaves nothing behind.
- `tests/merge.js` covers the status reporting, the marker refusal, a successful
  `-continue` (including its message) and `-abort`.

## 2.0.0 — 2026-12-22

The 2.x line opens with the operation a version control system is judged by:
merging two lines of work.

### `inv merge <branch> [@seq]`
- Three-way merge into the current branch. The merge base is the newest
  snapshot of the target whose *tree* the source also holds (snapshot ids embed
  the branch, so two branches never share one).
- Files only one side touched are taken wholesale; files both sides touched are
  merged line by line with an LCS edit script, and overlapping regions become
  marker blocks (`<<<<<<<`, `=======`, `>>>>>>>`) that name both branches.
- Binary files that both sides changed are reported as conflicts instead of
  being spliced; a file the other side deleted and we kept is left alone.
- A conflict-free merge commits the merged tree itself (message defaults to
  `merge <source> into <target>`); a conflict writes the markers, reports the
  paths and exits 1, leaving the commit to you.
- `-dry-run` reports without touching the disk, `-json` returns
  `{target, source, ancestor, written[], deleted[], conflicts[]}`, `-branch`
  picks the target and `-message` sets the commit message.
- `tests/merge.js` covers the self-merge refusal, the dry run, a clean merge of
  a branch-only file, the "nothing to do" second merge, and an overlapping
  conflict with its markers.

### `GET /api/grep?q=&i=1&path=<glob>`
- Content search over the head snapshot for the web UI and scripts:
  `{branch, seq, count, hits[{path, line, text}]}`, binary files skipped, 500
  hits capped, a bad pattern answers 400.

### Version
- `VERSION`, the kernel ABI banner and `inv version` all report 2.0.0.

## 1.14.0 — 2026-12-22

### Content search
- `inv grep <pattern>` searches the text of every file in the head snapshot and
  prints `path:line: text`, with `-path <glob>` to scope the walk, `-i` for
  case-insensitive matching and `-json` for `{path, line, text}` hits. Binary
  files and anything over 4 MB are skipped, results stop at 500 hits, an invalid
  pattern fails with the regex error, and no match exits 1 so scripts can test
  it.
- `tests/grep.js` covers the plain hit, case folding, `-path` scoping, the JSON
  shape, the binary skip, the empty result and both error paths.

## 1.13.0 — 2026-12-22

### Any two snapshots, side by side on the web
- `/compare?from=@a&to=@b&branch=<path>` diffs two snapshots instead of the
  working tree: an A/M/D table with sizes, then collapsible inline hunks for the
  changed text files (skipping anything over 64 KB, binary included).
- Every row on `/history` links to the comparison with the snapshot before it,
  so walking a change back one commit at a time needs no CLI.
- `tests/serve.js` covers the range header, the change badge and the
  "no snapshot at that sequence" answer.

## 1.12.0 — 2026-12-22

### File history, and restoring from the browser
- `inv log -path <glob>` keeps only the snapshots where a matching path
  appeared, changed or disappeared. The comparison runs over the whole history
  rather than the limited display window, so the answer is exact even when the
  file is old; `-json` obeys the same filter.
- `POST /api/restore {path, seq, branch?}` writes one snapshot version back into
  the working tree, and the `/blob` page grew a "Restore this version" button
  that calls it (with a confirmation), so recovering a file no longer needs a
  terminal. Errors answer 400/404/500 with a JSON reason.
- `tests/export-log.js` covers `-path` for exact paths, globs and JSON;
  `tests/serve.js` covers the restore endpoint and its 404.

## 1.11.0 — 2026-12-22

### Blame and patches on the web
- `GET /api/blame?path=&seq=&branch=` returns the same attribution `inv blame`
  prints, as `{branch, seq, path, lines[{line, seq, sha, message, text}]}`;
  a path that is not a file of that snapshot answers 404 with an error object.
- `GET /api/patch[?from=@a&to=@b&path=glob]` returns a unified patch —
  working tree against head by default, or between two sequences — as
  `text/plain`, so a browser or a script can pipe it straight into `patch -p1`.
- `/blame?path=&seq=` renders the attribution as a table that links each run of
  lines to its commit page, and `/api` now lists both endpoints.
- The patch builders behind `inv diff -p`, `/api/patch` and the snapshot
  comparison are one implementation (`working_tree_patch`, `snapshot_patch`), so
  the CLI and the server cannot drift apart.
- `tests/serve.js` exercises the blame page, both endpoints and the 404.

## 1.10.0 — 2026-12-22

### Patches and whole-snapshot restore
- `inv diff -p` (alias `-patch`) prints a real unified patch with three lines of
  context, `--- a/<path>` / `+++ b/<path>` headers and `@@ -l,c +l,c @@` hunks —
  for the working tree against head and for `diff @a @b` alike. Binary pairs
  collapse to one `Binary files differ` line instead of mangled bytes. Hunk
  numbers follow `patch(1)`, so the output pipes into `patch -p1`.
- `inv restore -all [@seq]` writes every file of a snapshot back, which turns
  "put the tree back the way @12 had it" into one command; a path is optional
  with `-all` and still narrows the restore when given.
- `tests/restore-diff.js` also checks the patch headers, the hunk header shape,
  the changed/added/deleted lines, the working-tree patch, and that `-all` does
  not invent files the snapshot lacks.

## 1.9.0 — 2026-12-22

### Line attribution
- `inv blame <path> [@seq]` replays a file's versions through an LCS line map
  and prints which snapshot last touched each line: `@seq  sha  line  text`.
  Untouched lines keep the snapshot that introduced them, rewritten lines belong
  to the version that rewrote them, and a file that disappears and comes back
  starts over. `-json` returns `{archive, branch, seq, path, lines[]}` with the
  snapshot id and message per line, `-branch` reads another branch, and Windows
  separators or a leading `./` are accepted.
- `tests/blame.js` covers the three-way attribution, the historical `@seq`
  target, the JSON shape, and the missing-path / missing-snapshot / deleted-file
  errors.

### Deletions finally reach the snapshot
- `inv status` counted a removed file as `D`, but `inv reg` compared only the
  written entries, so a folder whose single change was a deletion answered
  "already in the archive" and kept the file in the snapshot forever. A removal
  now commits: the snapshot drops the path, `status` goes clean, and `blame` /
  `restore` agree with the tree.

## 1.8.0 — 2026-12-22

### Snapshot services
- `inv diff @a @b` compares two snapshots of a branch instead of the working
  tree: statuses are relative to the left side (`A` appeared in `@b`, `D`
  disappeared, `M` content changed), honouring `-name-only`, `-stat`,
  `-path <glob>`, `-branch <path>` and `-json`, which also reports the two
  sequence numbers so a caller can name the comparison it got.
- `inv restore <path> [@seq]` writes one file back from a snapshot into the
  working tree (head when no sequence is given). The path may be an exact name,
  a directory prefix or a glob, `-dry-run` reports what would be written, and
  `-json` returns `{archive, branch, seq, dry_run, files}`. Every restored blob
  is re-hashed against its snapshot entry first, so a damaged object fails with
  an error instead of writing corrupt bytes.
- `tests/restore-diff.js` covers both: three statuses in both directions, the
  identical-snapshot case, `-path` filtering, glob restore, dry run, the JSON
  shapes, and the "path is not in that snapshot" error.

### Build
- The Rust shell build needs `windres`; `shell/build.ps1` now finds it next to
  the C++ toolchain instead of failing with "failed to run windres".

## 1.7.0 — 2026-12-20

### Web: branch switching
- The repository page has a real branch picker instead of a static badge:
  `/?branch=<path>` re-renders the file tree for that branch, so browsing does
  not need a server restart or a CLI round trip.
- The branch bar shows the tags pointing at the branch head.

### Releases move to the INV repository
- The CLI is `inv`; `Vanadium` is the kernel. Releases of the CLI now belong to
  `zssx-2026/INV`, and `inv update` reads that channel: the INSTALLED product and
  the KERNEL are no longer published under the same name.

## 1.6.0 — 2026-12-20

### JSON diagnostics
- `inv tag -json` prints the tags of the branch as an array of
  `{name, branch, seq, id, time, message}`.
- `inv doctor -json` prints the same diagnosis rows the text output shows —
  paths, free disk, language, self-test/command/error counts, Unicode and
  protocol counters, transport backend — plus the stored sign-ins, so a bug
  report or a CI gate can read it without scraping columns.
- `tests/json-doctor.js` covers both.

### Build
- `CMakeLists.txt` no longer aborts when nasm is absent (the `vd_asm` object
  target is referenced only when it exists) and pins `_WIN32_WINNT=0x0A00`, so
  an older MinGW whose headers default to a pre-Vista target still declares
  `GetTickCount64` and the rest of the modern API.
- `tls.cpp` and `socket.cpp` no longer depend on the newest SDK spellings: the
  ALPN blob layout, `SCH_USE_STRONG_CRYPTO`, `SP_PROT_TLS1_2_CLIENT` and
  `SECBUFFER_APPLICATION_PROTOCOLS` are defined locally when the SDK omits
  them, and the mixed `addrinfo` spellings are bridged with a cast. The kernel
  now also builds with GCC 9.3 (MinGW-w64 7.0) with every self-test passing
  (20006 checks, 0 failed).

## 1.5.0 — 2026-12-20

### Web: seeing what changed
- The `/compare` page renders an inline line diff for each modified text file
  (up to 20 files, 64 KiB each): unchanged head and tail are folded, removed
  and added lines are coloured with line numbers.
- `GET /api/diff` returns `{branch, changes:[{status, path, size, sha}]}` for
  scripts and for the page itself.
- `tests/serve.js` asserts the diff rows and the endpoint.

## 1.4.1 — 2026-12-20

### Options
- `inv update` accepts the flags it always read but the schema did not declare:
  `-path <dir>`, `-nocov`, `-normtemp`, `-fast`, `-opre`, `-osnap`, `-oofc`,
  `-openpage`. `-path` was rejected with "Unknown option -path for update" even
  though the code honoured it, so a download had nowhere to go.
- Verified end to end: a 1.3.9 build of the same tree finds 1.4.0 in the public
  channel, downloads it and matches the published sha256
  (`233950b0…decd5c54`).

## 1.4.0 — 2026-12-20

### `inv update` actually updates
- The update channel was pinned to `zssx-2026/Infinity-Vanade` and
  `zssx2026/Infinity-Vanade`, repositories that do not exist, and it looked up
  **the tag of the installed version** instead of a newer one — so every run
  ended in `HTTP 404` or "no installer asset in the release channel".
- It now lists the channel's releases, skips drafts and prereleases, picks the
  highest semantic version, understands both `v1.3.0` and `inv-1.3.0` tags, and
  only installs when that version is newer than the running one
  (`inv X is up to date (channel: …)` otherwise).
- The GitHub channel is the public `zssx-2026/Vanadium` repository, so a machine
  with no stored credential can check for updates; the Gitee mirror
  (`zssx2026/Vanadium`) is used when a token is present.
- The mirror fail-over after a failed download uses the same lookup.

## 1.3.0 — 2026-12-19

### Web: browsing a snapshot
- `/blob?branch=<path>&seq=<n>&path=<file>` shows one file **as it was in that
  snapshot** (snapshot message, time, commit link, size, raw link, current-version
  link), with the rest of the snapshot listed below so history can be browsed
  without the CLI. Binary files show a note instead of garbage.
- A commit page links each changed file to that snapshot's blob instead of the
  working-tree copy, so "what did this commit change" opens the right revision.

### Terminology
- The Simplified and Traditional Chinese catalogs now say 存档/存檔 everywhere;
  `inv info` and every other line no longer mix 归档 with 存档.

### Fixed
- `/blob` no longer depends on a helper defined later in the file (the first
  build of the page failed to compile), and an unknown snapshot answers 404
  instead of an empty page.

## 1.2.0 — 2026-12-19

### JSON output
- `inv log -json` prints the history as one array: `seq`, `branch`, `id`,
  `parent`, `time`, `message`, `files`, `bytes` and the `tags` pointing at that
  snapshot; `-n`/`-limit` and the other filters still apply.
- `inv diff -json` prints `{archive, branch, changes:[{status, path, size, sha}]}`
  with `A`/`M`/`D` statuses — the same change set the text output shows.
- `node tests/json.js` checks both, including tags in the history and the
  clean-tree case.

## 1.1.0 — 2026-12-19

### Commits with a message
- `inv snapshot [-m <text>] [path]` commits the working tree as a snapshot with
  the message you choose (`-message` is an alias). It is the explicit commit
  next to `inv add`, and it never prints the registration banner twice.

### Scriptable status
- `inv status -json` prints one object: `archive`, `root`, `branch`,
  `head_seq`/`head_id`/`head_message`, and the `added`/`modified`/`deleted`
  arrays (each entry with `path`, `size`, `sha`) plus `dirty`.

### Web
- The `/compare` page gained a commit form, backed by `POST /api/commit`; the
  endpoint runs the same handler as the CLI, so browser commits and
  `inv snapshot` produce identical archive state.
- `node tests/snapshot-web.js` covers all three (clean and dirty JSON, the
  message in `inv log`, the web commit reaching the archive).

## 1.0.0 — 2026-12-19

Version 1.0 is the first release with a stability promise: the command surface,
the archive format and the kernel ABI are frozen for the 1.x line
(`docs/stability.md`).

### Everything 1.0 ships
- **Snapshots and branches**: `init`, `add`/`reg`, `status`, `diff`, `log`,
  `rb`, `clone`, `fork`, `list`, `search`, `rm`, `unreg`, `name`, `compact`,
  `gc`, `verify`, `report`, `bench`, `self-test`.
- **Labels**: `tag` creates, moves (`-force`) and deletes snapshot tags;
  `log -tags` shows them; tags live in `.inv/meta.json`.
- **Export**: `export` writes a snapshot to a directory or one ustar file
  (`-tar`) without moving the branch head; `-force` overwrites.
- **History filters**: `log -since`/`-until` accept `@seq` or a date, `-grep`
  filters messages, `-stat` and `-oneline` shape the output.
- **Ignore rules**: `.invignore` with globs, directory forms and `!` negation,
  honoured by `status`, `diff`, `add` and the diff baseline; managed with
  `inv ignore`.
- **Accounts**: Infinity-account browser sign-in with a loopback callback,
  `login -status`/`-logout`/`-force`/`-page`, token via stdin or `INV_TOKEN`,
  `whoami` (with `-all` and `-json`), stale-credential warning.
- **Remote work**: `push`, `pull`, `clone`, `release` over the GitHub and Gitee
  APIs, `download` with 1–16 parallel ranges and digest verification.
- **Web surface**: `serve` with the repository home, file browser, history,
  commit view, branches, tags, compare, search and the JSON API.
- **Shell integration**: `prompt` and `shell-init powershell|bash|cmd` for a
  `[name] ` prompt prefix.
- **Strict arguments**: unknown options, extra positionals and unknown commands
  fail with a did-you-mean list instead of guessing.
- **Documentation**: 3.9 MB shipped manual — architecture, format, ignore,
  operations, troubleshooting, stability, plus generated references for
  commands, messages, error codes, HTTP tables, protocol codecs, Unicode
  coverage and all 20,000 self-test vectors.

## 0.18.0 — 2026-12-19

### Web interface
- `inv serve` now opens on the branch the workspace actually commits into
  (`/<archive name>`) instead of the empty root snapshot — the site used to look
  like an empty archive. Archive detection also accepts the layout-2
  `.inv/` directory, so `serve` no longer reports "Not an inv archive" on any
  archive written since 0.6.
- New pages: `/tags` (every tag with its snapshot, create and delete),
  `/compare` (working tree versus head, the `inv status` change set) and
  `/search?q=` (branches, commit messages, tracked paths). The header gained the
  matching navigation and a search box.
- New endpoints: `POST /api/tag` and `POST /api/untag`; they call the same store
  calls as `inv tag`, so a browser action and a command produce identical state.
- `node tests/serve.js` drives the server end to end (pages, search, tag API).

## 0.17.0 — 2026-12-19

### Documentation
- `inv info -unicode <file>` writes the generated width/category tables as one
  row per run of code points (`docs/unicode.md`, 4230 ranges over
  U+0000–U+10FFFF).
- `inv info -names <file>` writes every named code point in the Basic
  Multilingual Plane with its glyph, width and category
  (`docs/characters.md`, 55,591 rows).
- The shipped documentation set is now 3.9 MB, so the installer carries a
  complete manual rather than a stub.

## 0.16.0 — 2026-12-19

### Documentation
- `docs/` is now a real manual: architecture, byte-level archive format,
  `.invignore` semantics, operations and troubleshooting, plus generated
  references for commands, messages, error codes, HTTP tables and protocol
  codecs (`tools/docs/gen_docs.mjs`).
- `docs/selftest.md` lists every generated self-test vector with its result.

### Self-test
- `inv self-test -export <file>` writes the whole vector table as Markdown, so
  the published numbers are the numbers the binary runs.

## 0.15.0 — 2026-12-19

### Ignore rules
- `.invignore` at the archive root keeps build output, caches and secrets out of
  snapshots. `status`, `diff`, `add`/`reg` and the commit baseline all honour it,
  so an ignored folder no longer shows up as deleted.
- Patterns are globs: a bare name matches any path segment (`build` hides
  `src/build`), `*`/`?` work as usual, a pattern with a slash matches the whole
  relative path, a trailing slash means directories only, and `!` re-includes a
  path (a pruned folder stays pruned, as in git).
- `inv ignore` lists the rules, `inv ignore <pattern>` adds one, `-d <pattern>`
  deletes one and `-clear` empties the file.

## 0.14.0 — 2026-12-19

### Tags
- `inv tag <name> [@seq]` labels a snapshot (the branch head when no sequence is
  given), `inv tag` lists the tags of the current branch and `inv tag -d <name>`
  deletes one. Re-pointing an existing tag needs `-force`, so a tag keeps meaning
  the snapshot it was created for. Tags live in `.inv/meta.json` under `tags`
  and survive compaction, gc and reopening the archive.

### History
- `inv log -tags` prefixes every snapshot with the tags pointing at it.

### Export
- `inv export -tar` writes an uncompressed ustar archive instead of a
  directory (`<archive>@<seq>.tar` by default), readable by bsdtar/7-Zip/GNU tar;
  `-force` overwrites an existing tar.

## 0.13.0 — 2026-12-19

### Export
- `inv export <seq> [dir]` writes a snapshot's tree into a directory without
  moving the branch head (the rollback without the rollback): the branch
  defaults to the active environment, then `/<archive name>`, then `/`, and the
  target defaults to `<archive>@<seq>` under the current directory. A directory
  that already holds files needs `-force`; a missing snapshot fails with the
  usual `store.no_snapshot` error.

### History filters
- `inv log -since <@seq|date>`, `-until <@seq|date>` and `-grep <text>` narrow
  the listing; a bare date covers the whole day, so `-until 2026-12-19` keeps
  that day's snapshots.

### Identity
- `inv whoami` prints the Infinity account this machine is signed in as (host,
  account, sign-in date and age) and exits 1 when signed out; `-all` lists every
  stored host and `-json` emits `{signed_in, host, accounts:[…]}`.

## 0.12.0 — 2026-12-19

### Credentials
- `inv login -status` warns when a stored credential is 30 days or older
  (`Credential for <host> is N days old; run inv login -force to renew`), using
  the new `parse_iso()` helper.

### Arguments
- Option values are no longer counted as positionals, so `inv login -page ologin
  <url>` validates cleanly while `inv login <a> <b>` still fails.

## 0.11.0 — 2026-12-19

### Strict arguments
- The dispatcher validates arguments against the schema before a handler runs:
  unknown options fail with `Unknown option <flag> for <command> Did you mean: …`
  (edit-distance near misses from that command's options and the global ones),
  extra positionals fail with `Too many arguments for <command> (got N)` plus
  the usage line, and an unknown command suggests the closest command name.
- Optional arguments keep their silent defaults (`inv active` binds the current
  directory, `-branch` defaults to `/`); nothing extra is printed.
- `tests/active.js` asserts the three rejections alongside the prompt flow.

## 0.10.0 — 2026-12-19

### Prompt integration
- `inv prompt` prints the prefix for the active environment (`[<name>] `, empty
  when nothing is active) so a shell prompt can concatenate it; `-branch` adds
  the branch (`[<name>:/dev] `).
- `inv shell-init <powershell|bash|cmd>` prints the matching hook: a PowerShell
  `prompt` function, or `PS1`/`PROMPT_COMMAND` for bash and zsh. cmd.exe cannot
  substitute a command into `PROMPT`, and the command says so.
- Existing command output is untouched.

## 0.9.0 — 2026-12-18

### Environments
- `inv active` is now a real command (it was implemented but never registered,
  so the CLI answered `unknown command`). Bare `inv active` reports the bound
  environment (`Active environment: <name> at <path> (branch /x)`) and exits 1
  when none is set; `inv active <dir>` (or `-path`) binds an archive, with
  `-branch` selecting the branch.
- `inv clear` is registered too: it forgets the active environment.
- Both are documented in `inv help`, `schema/commands.json` and the message
  catalog (en / zh-cn / tr-cn / am-en).
- `tests/active.js` covers activate → report → clear.

## 0.8.0 — 2026-12-18

### Sign-in visibility
- `inv login -status` shows when each credential was saved
  (`… as <user> — credential saved <iso>`).
- `inv remote -json` emits the machine-readable view (`remotes` plus every
  stored `sign_in` with host, user and save time) for scripts and dashboards.
- Remote operations that need a token now name the host in the error
  (`Login required for <host>. Run inv login`) instead of a generic hint.
- `msgf3()` joins the formatting helpers so three-placeholder messages work.

## 0.7.1 — 2026-12-18

### Sign-in
- `inv login -token -` reads the token from stdin, keeping it out of the shell
  history and the process list; `INV_TOKEN` supplies it for unattended runs.
- `inv login -logout -all` signs out of every stored host in one call.
- Rejecting an explicitly requested but empty token (stdin empty and `INV_TOKEN`
  unset) with a clear message instead of silently opening the browser.

### Tests
- `tests/login-cred.js` covers the stdin token, the `INV_TOKEN` fallback and
  `-logout -all`, alongside the existing status/logout/force/page cases.

## 0.7.0 — 2026-12-18

Infinity account sign-in is the headline: `inv login` now authorizes against the
maintained Infinity site in the browser and the credential is used by the whole
remote stack.

### Sign-in
- `inv login` opens `https://infinity-studio-craft.github.io/login/oauth/` with a
  loopback callback; the CLI waits for the approval redirect and stores the
  credential for that host.
- `inv login -status` lists every host with a stored credential (Infinity first)
  and exits 1 only when nothing is signed in.
- `inv login -logout` clears the Infinity credential; the entry is removed from
  `credentials.json` rather than left as a null placeholder.
- `inv login -page <oauth|ologin>` selects `/login/oauth/` (default) or `/login/`.
- Re-running `inv login` with a credential present is a no-op that names the
  current account; `-force` re-runs the browser authorization.
- `inv remote` and `inv doctor` report the sign-in (`sign-in <host> as <user>`,
  or `not signed in`).
- `inv login` and its status text are localized (en / zh-cn / tr-cn / am-en).

### CLI
- `-help` / `-h` / `--help` no longer run the command: `dispatch()` intercepts
  them for every command and prints that command's usage (`inv login -help`
  used to start a real sign-in, `inv clone -help` used to clone).
- Unknown `-page` values are rejected with exit code 2.

### Tests
- `tests/login-e2e.js`: stub Infinity page → loopback approval → credential file.
- `tests/login-cred.js`: `-status` exit codes, `-logout` clearing, `inv remote`
  and `inv doctor` sign-in rows, `-page` handling, and the idempotent re-login.

## 0.6.9

- Remote uploads over the native transport (winsock2 + schannel), installer and
  acceptance gate hardening.
