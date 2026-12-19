# inv 1.x compatibility promise

Version 1.0 freezes the three interfaces a user or a script can depend on.

| Interface | Frozen document | What a 1.x release may still change |
| --- | --- | --- |
| command line | [commands](commands.md) | new commands, new options, new output lines — never a renamed or repurposed flag, never a removed command |
| archive format | [format](format.md) | a newer layout version, written only with an in-place migration on open; a 1.x binary always reads layout 2 |
| kernel ABI | `include/vanadium/vd.h` (`vanadium-abi-1`) | additions only; existing exported functions keep their signature |

## Exit codes

`0` success, `1` a handled failure (including "not signed in" from `login -status`
and `whoami`), `130` cancelled by the user, other values a specific error code
from [errors](errors.md). These meanings do not change inside 1.x.

## Repository layout on disk

Everything the archive writes stays under `<workspace>/.inv/`, as described in
[format](format.md). No 1.x release writes an archive byte outside that
directory.

## Deprecations

Removal needs a deprecation first: the command or flag keeps working, prints a
warning, and disappears no earlier than the next major version.
