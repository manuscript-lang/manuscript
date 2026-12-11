# Optimized-MIR cache

* Status: **Proposed** (2026-12-07, checked against `8e2516a5`)
* Authors: [Chinmay](https://github.com/chinmaymk)
* Implementation: this PR (whole-module cache). The per-function cache is not implemented.
* Direction: "go with the whole-module cache first" (Chinmay, 2026-12-07), as the first step of [c-compiler-line-budgets](c-compiler-line-budgets.md)

## Summary

- Problem: after any edit, `ms build` re-runs the optimizer over the whole program, even when the lowered MIR is unchanged.
- Change: a lossless binary form of `MirModule` (`mir_codec`). The optimizer's output is cached under the hash of its encoded input.
- Decision requested: none. The cache is private to the build tree and cannot change a program's output (see Verification).

## Motivation

On `bench/perf/tools/web_bench.ms` (Release, `ci` preset), a cold build takes about 1.0 s. A trailing-comment edit rebuilt in 0.49 s before this change, because the optimizer and the per-file objects still ran. With it, the rebuild takes 0.16 s. The effect grows with program size: optimizing ms1 (197k lines) costs 6 s wall and 11 s CPU.

A per-function cache would help more, but the optimizer is not function-local:

- Entry ranges flow from callers to callees.
- `ii_fields` interface facts are module-wide.
- The inliner reads other functions' bodies.
- Specialization creates clones.

Caching per function first would be unsound. The whole-module cache is sound today, and the codec it needs is the same one the per-function route needs.

## Design

`compiler/mir/mir_codec.c` writes and reads a module with one routine per structure. A single `Codec` carries a direction flag, so a field cannot be written without being read. Integers are LEB128, signed ones zigzag. The header holds a version and the `sizeof` of every structure the codec copies, so a build that changes a structure decodes nothing old.

Reading is bounds-checked. A count must not exceed the bytes left, a number must fit its type, and the bytes must be consumed exactly. Corrupt input fails with a reason and never over-allocates.

Interned tables (names, strings, types) are written in id order and re-interned on read. The decoder checks that every id comes back the same. The by-name indexes are rebuilt by `mir_decls_reindex`.

`driver/backend.c` `optimize_cached` runs after `mir_pipeline_prepare` and before `mir_optimize`:

1. Encode the module. Append the `compact` flag.
2. The key is the 128-bit hash of those bytes. The cache generation directory is already scoped to the compiler binary, so a new compiler never reads an old entry.
3. On a hit, decode and replace the module, skipping the optimizer. On a miss, optimize, encode and store.

`MS_CACHE=off` skips all of it. `MS_CACHE=verify` always recomputes and fails on any byte difference from a stored entry.

## Verification

- `decode(encode(m))` re-encodes to identical bytes and prints identically, checked on a small program and on ms1 (30 MB).
- Cached and uncached builds of `async-primitives` and `web_bench` are byte-identical binaries.
- `cache_run` caught a real decode bug during development: `MirFunc.entry` holds two words per slot, and the first codec wrote one. The CGU keys of a decoded module differed from a fresh one. The test now guards the codec on every run.
- `MS_CACHE=verify` on `web_bench` after an edit passes.

## Measurements

All on `ci` preset, one machine, medians of single runs, so read them as shape and not as benchmarks.

| Scenario (`web_bench.ms`, Release) | Time |
| --- | --- |
| cold, empty cache | 0.99 s |
| unchanged rebuild (link manifest hit) | 0.12 s |
| trailing comment edit, before this change | 0.49 s |
| trailing comment edit, with this change | 0.16 s |

The optimized module itself is identical in all cases: the binary hash matches `MS_CACHE=off`.

## Non-goals

- No change to what the optimizer computes, to pass order, or to the generated code.
- No change to the per-file object cache or the link manifest. They still key on canonical MIR, which is now the same for a decoded module as for a fresh one.
- No shared or remote cache. Entries are local and untrusted input is still bounds-checked.

## Alternatives considered

- Cache per function now: unsound, see Motivation.
- Cache only the final MIR after `mir_pipeline_finish`: the glue and data it adds are cheap to rebuild, and the key would then depend on more state.
- Key on source hashes instead of MIR: misses whenever lowering changes and needs a separate invalidation story.
- Use `memcpy` of the structures: ties the format to pointers and padding.

## Risks

- A field added to a MIR structure and missed in the codec decodes silently wrong. The `sizeof` header forces the codec to be revisited when a structure's size changes. `verify` mode and `cache_run` catch the rest.
- Entries are larger than the source (30 MB for ms1). The cache is pruned by size already (`MS_CACHE_MAX_MB`).

## Rollout

The cache is on by default like the object cache, and `MS_CACHE=off` is the escape hatch. There is no flag for the codec alone, because a second switch would be a second untested configuration.

## Next

Make entry ranges, interface facts and specialization explicit per-function inputs, then key each function on a Merkle hash over its call graph.
