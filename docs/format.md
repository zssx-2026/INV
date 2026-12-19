# inv — archive format (layout version 2)

This is the byte-level specification of what `inv` writes. Everything here can
be checked against a real archive: `inv init` in an empty folder creates the
same shape in under a second.

```
<workspace>/
├── .inv/                       archive root (never committed, never scanned)
│   ├── meta.json               archive metadata, branch table, tags
│   ├── <branch-id>.inv         one registration record per workspace
│   ├── objects/ab/cd/<sha256>  content-addressed objects
│   └── branches/<branch-id>/
│       ├── head.json           current sequence pointer
│       └── history.jsonl       one snapshot per line, oldest first
└── .invignore                  optional ignore rules
```

Anything else in the workspace is user content. `status`, `diff` and `add`
skip `.inv/`, any dot-entry at the workspace root, and the archive metadata
directories (`objects/`, `branches/`, `meta.json`, `invar.json`) by rule, not by
convention.

---

## 1. `meta.json`

```json
{
  "version": 2,
  "name": "fmt-a",
  "type": "nodeonly",
  "id": "d1d37cf76d55d3f971db2b67c6eca354",
  "created": 1797649165108,
  "branches": [
    {
      "id": "8a5edab28263",
      "path": "/",
      "name": "root",
      "parent": "",
      "created": 1797649165108,
      "head_seq": 1,
      "is_node": true,
      "system": true,
      "children": ["/fmt-a"]
    },
    {
      "id": "ad669219beaf",
      "path": "/fmt-a",
      "name": "fmt-a",
      "parent": "/",
      "created": 1797649165199,
      "head_seq": 1,
      "is_node": false,
      "system": false,
      "children": []
    }
  ],
  "tags": {
    "v1": { "branch": "/fmt-a", "seq": 1 }
  }
}
```

| Field | Meaning |
| --- | --- |
| `version` | layout version; `2` is the current writer, `1` is the pre-0.6 flat layout |
| `name` | archive display name; `inv name <name>` rewrites it and re-points the mirrored branch |
| `type` | `full`, `nodeonly` or `least` — how much of a snapshot `rb` reconstructs |
| `id` | random 128-bit archive id; the registration records carry it so a workspace can prove which archive it belongs to |
| `created` | creation time in milliseconds since the Unix epoch |
| `branches[]` | the branch table, including the system root `/` |
| `tags` | optional; `name → {branch, seq}`. Written only when tags exist |

A branch `id` is the first 12 hex characters of the SHA-256 of its path, which
is stable across renames of the archive as long as the path is unchanged.

### Archive types

| Type | `rb` behaviour |
| --- | --- |
| `full` | expand the snapshot: every entry is materialised |
| `nodeonly` | find the nearest node below the branch first, then materialise from there |
| `least` | materialise the snapshot directly, without the node search |

The type is chosen at `inv init -type <t>` and stored in `meta.json`; `inv set`
can override it per archive.

## 2. Registration record `<branch-id>.inv`

Written by `inv reg` / `inv add` into `.inv/`, one file per workspace:

```json
{
  "version": 1,
  "id": "ad669219beaf",
  "archive": "d1d37cf76d55d3f971db2b67c6eca354",
  "name": "fmt-a",
  "type": "nodeonly",
  "path": "/fmt-a",
  "dir": "C:/Users/REDMI/AppData/Local/Temp/fmt-a",
  "created": 1797649165199,
  "registered": 1797649165213,
  "head": 1
}
```

`dir` is the absolute directory the branch mirrors, `path` its branch path,
`head` the sequence the registration saw. `inv unreg` removes the record; the
snapshots stay in the archive.

## 3. `head.json`

```json
{ "head_seq": 1, "id": "995c093b…", "time": 1797649165207 }
```

A pointer, nothing more. Losing it is recoverable: the last line of
`history.jsonl` is the same information.

## 4. `history.jsonl`

One snapshot per line, oldest first, no trailing commas, UTF-8:

```json
{"seq":1,"branch":"/fmt-a","time":1797649165207,"message":"register","parent":"",
 "entries":[{"path":"a.txt","dir":false,"size":6,
             "sha":"5891b5b522d5df086d0ff0b110fbd9d21bb4fc7163af34d08286a2e846f6be03",
             "crc":-2234358720537075547,"mtime":1797649165161,"mode":420}],
 "id":"995c093b2e79d53d2a163f2fc2c87564799c7b6455f440e2ebb91609c95b2f24"}
```

| Field | Meaning |
| --- | --- |
| `seq` | 1-based sequence, dense per branch |
| `branch` | the branch path this snapshot belongs to |
| `time` | commit time, ms since epoch |
| `message` | the snapshot message: `init`, `register`, or the `-message` text |
| `parent` | snapshot id of the parent, `""` for the first snapshot |
| `entries[]` | the manifest |
| `id` | SHA-256 of the canonical snapshot body (the hex is the identity) |

### Entry records

| Field | Type | Meaning |
| --- | --- | --- |
| `path` | string | archive-relative, `/`-separated, no leading slash |
| `dir` | bool | directory marker; a directory entry carries no hash |
| `size` | integer | content length in bytes |
| `sha` | hex string | SHA-256 of the content (directories: `""`) |
| `crc` | integer | CRC-64/XZ of the content, stored as a signed 64-bit value |
| `mtime` | integer | modification time, ms since epoch |
| `mode` | integer | POSIX mode bits; `420` = `0644`, `493` = `0755` on Windows |

A snapshot is therefore a manifest, not a copy: two snapshots that share
content share objects, and a snapshot of an unchanged tree is a handful of
bytes.

## 5. Objects

```
.inv/objects/58/91/5891b5b522d5df086d0ff0b110fbd9d21bb4fc7163af34d08286a2e846f6be03
```

- the name is the SHA-256 of the stored bytes;
- the directory split is the first two and the next two hex characters;
- writing is atomic (`write_file_atomic`: write to a temporary name, then
  rename), so an interrupted `add` never leaves a half object that later looks
  valid;
- `inv compact -level 0..9` rewrites objects at another compression level;
  `inv gc` deletes objects no snapshot references; `inv verify` re-hashes every
  object and reports bad ones.

## 6. Layout migration

Reading is tolerant, writing is not:

1. If `.inv/meta.json` exists, the archive is layout 2.
2. Otherwise a flat `meta.json` or `invar.json` next to the workspace marks the
   pre-0.6 layout; it is migrated in place on first open (`Updating archive.` /
   `Update done.`), moving `objects/`, `branches/`, `history.jsonl` and
   `head.json` under `.inv/`.
3. A directory without any of those is not an archive: commands fail with
   `Not an inv archive: <path>` (code 3001).

The writer always writes the current layout. An older `inv` binary refuses a
newer `version` rather than guessing.

## 7. Integrity model

| Check | Command | What it verifies |
| --- | --- | --- |
| object hashes | `inv verify` | every object's bytes hash to its name |
| snapshot identity | `inv verify` | each history line's `id` matches its canonical body |
| rollback fidelity | `inv rb -yes` | written files match the recorded SHA-256, then CRC-64 |
| export fidelity | `inv export` | the same hashes, on the export target |
| pack transfer | `inv pull` | SHA-256 and CRC-64 of the downloaded pack |

CRC-64 is XZ-flavoured (`crc64_hex(crc64("123456789")) == "995dc9bbdf1939fa"`),
which the self-test asserts on every build.
