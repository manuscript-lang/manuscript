[Wiki](../index.md) › [Tooling and docs](index.md)

# A run over many targets reads, hashes and parses each file once

Verified: `ms check` of a workspace loads every member as its own target, and members share modules, so warm `ms check tools/ms1` (17 targets) read, hashed and parsed 404 files 1,361 times: 12.27B instructions, 3.3B in the parser and 1.5B hashing source for `.msmod` keys. `MsSources` (`project.h`) keeps each disk file's text, sha256 and clean tree by canonical path for the run; the same run is now 8.80B. The `.msmod` key hashes the file's stored digest, not its text.

Rules that keep it correct: trees intern into the table's one name table, so every input given the table checks with `ms_sources_names` and inputs run one at a time. A check never writes a graph module's tree (only bundled modules are deferred, on a clone). Unsaved editor contents, generated embed modules and trees that parsed with problems are never kept. A file is read once per run, so `MS_CACHE=verify` and the language server load without a table.

Apply when: adding a command that checks several targets in one process, or anything that writes to a parsed tree.
Evidence: `read_source` and `parse_source` in `src/compiler/project/load.c`, `analyze` in `src/cli/check_command.c`, fixture `tests/commands/check/workspace-shared-module`.
Verify: `MS_CACHE=verify ms check --only types <workspace>` and the plain run print the same diagnostics; `valgrind --tool=callgrind ms check --only types tools/ms1` stays near 8.8B.
