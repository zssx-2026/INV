# inv — `.invignore`

`.invignore` keeps build output, caches, logs and local secrets out of
snapshots. It is a plain UTF-8 text file at the archive root, one pattern per
line. Without it, `inv add` captures everything the scanner sees.

```text
# build output
build
dist
target
*.o
*.obj
*.pdb

# local state
.env
*.local.json
!env.example

# keep the release notes trackable
!docs/release/
```

`status`, `diff`, `add`/`reg` and the diff baseline all use the same rules, so a
path that is ignored is never committed *and* never reported as deleted.

---

## 1. Managing the file from the CLI

```powershell
inv ignore                    # list the rules (nothing printed when empty)
inv ignore build              # append a rule
inv ignore '*.log'            # globs are fine; quote them in PowerShell
inv ignore '!kept.log'        # append a negation
inv ignore -d '*.log'         # remove one rule (exit 1 when it is absent)
inv ignore -clear             # empty the file
```

`inv ignore` edits the file in place and keeps your comments and ordering; hand
edits and CLI edits are the same file.

## 2. Pattern syntax

| Pattern | Matches |
| --- | --- |
| `build` | any path segment named `build`, at any depth: `build/`, `src/build/`, `src/build/x.o` |
| `*.o` | any segment ending in `.o` |
| `notes/*.md` | the whole relative path, from the archive root |
| `build/` | directory segments only (a file named `build` is kept) |
| `!keep.txt` | re-includes `keep.txt` after an earlier rule hid it |
| `# comment` | ignored; blank lines are ignored too |

Matching is applied per path segment when the pattern has no `/`, and to the
whole relative path when it has one. `*` and `?` are the usual glob characters.

### Re-inclusion rules

Rules are applied in order and the last match wins, so `!` can bring a path
back:

```text
*.log
!important.log        # important.log is tracked again
```

A directory that is ignored is pruned *before* its children are examined, which
is the same behaviour git has: you cannot re-include a file inside an ignored
folder. Ignore the folder's contents instead:

```text
build/*
!build/keep.bin
```

## 3. What is always ignored

Regardless of the file:

- `.inv/` — the archive itself;
- every other dot-entry at the workspace root (`inv` treats `.foo` at the root
  as tooling state, never as content);
- the archive metadata directories (`objects/`, `branches/`, `meta.json`,
  `invar.json`).

Nested dot-entries (for example `src/.keep`) are ordinary files and are tracked.

## 4. Traps worth knowing

- **Changing rules after a commit does not delete anything.** A path that was
  committed once stays in the snapshot; add the rule before the first `add`,
  or remove the path explicitly later.
- **Ignoring a folder hides the deletion of a tracked folder.** If `build` was
  tracked and is now ignored, `status` no longer mentions it. Untrack it by
  committing the tree without it (temporarily drop the rule) if you care.
- **Only the archive root is read.** A `.invignore` inside a sub-directory is
  user content and has no effect.
- **Patterns are case-sensitive**, like the archive's path keys.
