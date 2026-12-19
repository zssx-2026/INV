# inv documentation

`inv` is a version control system for a working folder: it keeps snapshots of a
tree in a hidden `.inv` directory next to it, verifies everything it writes with
SHA-256 and CRC-64, and can publish the archive to a GitHub or Gitee release
with the native release API.

Start with [operations](operations.md) if you want to install and use it, and
with [architecture](architecture.md) if you want to change it.

| Document | Contents |
| --- | --- |
| [operations](operations.md) | install, first run, environment variables, settings, profiles, accounts, scripting, housekeeping |
| [commands](commands.md) | every command with its usage line, options and all four summaries (generated) |
| [format](format.md) | byte-level archive format: `meta.json`, registration records, `head.json`, `history.jsonl`, objects |
| [architecture](architecture.md) | layers, startup path, store, transport, code generation, packaging, tests |
| [ignore](ignore.md) | `.invignore`: pattern syntax, re-inclusion, what is always ignored |
| [stability](stability.md) | what 1.x freezes: command surface, archive format, kernel ABI, exit codes |
| [troubleshooting](troubleshooting.md) | symptom → cause → fix for the failures people actually hit |
| [messages](messages.md) | the whole message catalogue in four languages (generated) |
| [errors](errors.md) | every numeric error code and its text (generated) |
| [http](http.md) | status codes, header names, MIME types the transport resolves (generated) |
| [protocol](protocol.md) | field codecs and their vectors (generated) |
| [unicode](unicode.md) | Unicode width and general-category ranges (generated) |
| [characters](characters.md) | every named BMP code point with its width and category (generated) |
| [selftest](selftest.md) | every generated self-test vector and its result (generated) |
| [changelog](changelog.md) | release notes |

The documents marked *generated* are produced from `schema/*.json` by
`tools/docs/gen_docs.mjs` and `inv self-test -export`, so they always describe
the binary they ship with.

## Four languages

Every message, every command summary and every error text exists in English,
简体中文, 繁體中文 and American English. `inv -lang zh-cn …` selects one for a
single run; `inv set lang zh-cn` makes it the default.
