# Key per-file LLVM units from their MIR

* Status: **Proposed** (2026-12-07, `80ba09a9`). Independent skeptical review applied: it found six unhashed emitter reads (range facts, C layout flags, extern call shape, linkage and entry, declared data size, unit tag), all now in the key; a hole it missed, the entry ranges `emit_entry_assume` reads, was found afterwards by an edit test and is hashed too (`CacheRun.cmake`, "caller range edit").
* Authors: [Chinmay](https://github.com/chinmaymk) (with Claude)
* Implementation: not yet implemented
* Supersedes / Extracted from: ports ms1's `mir-keyed-parallel-llvm-cgus.md` to the C compiler

## Summary

- Problem: after one edit the C compiler writes the IR of every per-file unit (6.7 s on ms1) only to find the objects cached.
- Change: key each unit from its MIR plus what the emitter reads beyond it, and skip emission for cached units.
- Decision requested: approve a key that is checked only by `MS_CACHE=verify`.

## Motivation

- Measured (4 cores, Release build of `compiler/cli`, `MS_BUILD_TIMES=1`): an unused function added gives 290 of 290 objects cached, yet `emit` takes 6.7 s of a 26 s build.
- The Debug (Cranelift) path already keys from canonical MIR (`ms_cli_cl_cgu_key`); the LLVM path hashes the text, so it must write it first.

## Detailed design

- `ms_cli_llvm_cgu_mir_key` (`src/cli/cache_keys.c`) hashes: compiler build, LLVM library build, triple, object options (`speed`, `debug`, `vectorize`, `verify`), emit options (`places`, `wide_leaves`, `wide_hide`, `poison_slots`), the unit's table inputs, and `hash_cgu_canon`, the canonical unit text the Cranelift key already used (now one shared function).
- The emitter reads one thing outside the unit's own text: the purity hint (`emit_hints.c`) walks the bodies of callees. `emit_purity_new`/`emit_purity_of` expose it, and the key hashes the bit of every function the unit holds or declares.
- `emit_program` (`src/cli/backend.c`) computes the key for each unit of a multi-unit LLVM build, looks it up, and writes IR only for misses. A hit carries `cache_hit` and the object path; `make_objects` (`pipeline.c`) uses a unit's own key when it has one and the IR hash otherwise (single unit builds).
- `ms_backend_object_options` builds the LLVM options in one place for the key and for the compile, so they cannot drift.
- `MS_CACHE=verify` never probes: every unit is emitted and compiled, and the bytes are compared with the object stored under the same key. That is the check that an emitter read is missing from the key.

## Risk

A missing input links a stale object without any error. The emitter has many readers; the key relies on `hash_cgu_canon` covering types, externs, data and glue as for Cranelift, and on purity as the only whole-program fact. Evidence so far: `MS_CACHE=verify` of ms1 (291 units) after an unused-function edit and after a body edit matched byte for byte; `cmake/CacheRun.cmake` verifies after edits.

## Components touched

| Component | Change | Test |
| --- | --- | --- |
| `src/cli/cache_keys.c` | shared `hash_cgu_canon`, new LLVM key | `cmake/CacheRun.cmake` (edit, verify) |
| `src/compiler/emit/emit_hints.c` | purity holder | verify run |
| `src/cli/backend.c`, `pipeline.c` | probe before emit, unit keys | `cmake/CacheRun.cmake` |

## Alternatives considered

- Do nothing: 6.7 s per edit of a 26 s build.
- Cache the IR text by MIR key: still writes nothing less than the key needs, and stores 150 MB.
- Make `emit_cgu` report what it read: sound by construction, but every read site changes; a good follow-up if verify finds a hole.
