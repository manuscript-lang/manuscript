# A unit per module in Debug

* Status: **Proposed** (2026-12-09, checked against `3354e1f5`; skeptical review: Revise, all 5 blocking findings addressed: a real bundled-function example, the `lexer.ms` cost explained, damaged cache entries heal instead of failing, the instance rule states the bundled case, wiki updated)
* Authors: [chinmaymk](https://github.com/chinmaymk)
* Implementation: this PR (`src/cli/units.c`)
* Extends: [per-file-debug-compilation.md](per-file-debug-compilation.md), [build-cache-redesign.md](build-cache-redesign.md)
* Direction: "an unchanged module whose object is cached contributes only signatures and facts; Debug only; no perf regressions" (thread brief, 2026-12-09)

## Summary

- Problem: a Debug build lowers and optimizes standard-library code it already has an object for, every build.
- Change: every module, bundled ones too, is a unit with its own cached object, keyed before it is lowered.
- Decision requested: none for Debug; the Release follow-up needs the owner (Stages).

## Motivation

Measured at `5bfb11e1`, x86-64 Linux, `MS_BUILD_TIMES=1 ms build --build-type Debug`, warm cache, one body edit between builds, median of 5 (lower, then opt + emit):

| Program | Edit | Before | After |
| --- | --- | --- | --- |
| one file, parses JSON | `main` | 10.8 + 23.7 ms | 1.0 + 6.0 ms |
| `tools/ms1` (278 files) | `cli/src/main.ms` | 268 + 808 ms | 112 + 500 ms |
| `tools/ms1` | `syntax/src/lexer.ms` | 30 + 63 ms | 41 + 65 ms |
| `tools/ms1` | a generic body in `json_out.ms` | 1725 + 1730 ms | 513 + 771 ms |
| `tools/ms1` | cold, `MS_CACHE=off`, whole build | 17.5 s, 111 MB binary | 11.4 s, 89 MB |
| one file, parses JSON | cold, `MS_CACHE=off` | 16.6 + 59.8 ms | 17.5 + 53.3 ms |

- Cause (verified, `lower_func.c` `is_non_generic_user_target` at `5bfb11e1`): only non-generic functions of user files were shared between objects. Every file that calls `exists` of `@std/os/fs.ms` lowered, optimized and emitted its own copy of it and of all it calls.
- The `lexer.ms` row: the same single module is lowered before and after. The 11 ms is reading two small entries for each of 338 units; callgrind puts the whole build at 3.56G instructions against 3.53G. `lld` takes 183 ms against 203 ms there (fewer duplicate copies), so the build is level.
- `lld` on the one-file JSON program: 81 to 99 ms before, 74 to 84 ms after, with 18 objects instead of 1.
- A one-file program had no unit at all: it took the whole-program path, whose key is a hash of the optimized MIR, so it lowered and optimized everything to find out nothing changed.
- Non-goal: the front end. Hello spends 35 ms there and 2 ms here; that is thread B's.

## Detailed design

### Units

- A unit is one module: a user file or a bundled standard-library module. Its object defines the module's *unit functions*: source functions and methods that take no type argument (`is_unit_function`, `lower_func.c`).
- A unit function has one linker name in every unit and build: `<name>.<16 hex of sha256("ms-ext-fn-v1", module id, receiver type, name)>` (unchanged from the per-file path).
- A unit defines only the unit functions it is *wanted* for: those another unit calls, and the ones they call in the same module. The entry module's unit also defines `main`.
- Generic instances, closures, vtable thunks and glue stay private (`ML_INTERNAL`) to the unit that uses them, as today. So `List[Token].push` is lowered in each unit that calls it.

```ms
import exists from "@std/os/fs.ms"

fn label(found Bool) String {
	return if found { "yes" } else { "no" }
}

fn main() Void {
	names := ["a", "b"]
	print(f"{label(exists("x").get_or(false))},{names.length()}")
}
```

- Measured: this builds 4 units of 139 modules. The file's unit defines `main` and `label` and its needs entry is one line pair, `@std/os/fs.ms` / `exists.efa3d594225f2659`. `List[String].length` is an instance, private to the file's unit.
- Not unit functions: bodiless intrinsics (`String.split`), `external` functions, and bodies the checker deferred (`is_seedable_func`, `lower_file.c`). They are lowered where they are called, as before.

### Generic instances and glue (the rule thread I depends on)

Each belongs to the unit whose code uses it, is `ML_INTERNAL` there, and has no key of its own:

| What | Covered in a user unit by | In a bundled unit by |
| --- | --- | --- |
| generic instance, also one reached through another generic | `dep_hash` (`ms_lower_unit_dep_hashes`: generic bodies and borrowed-result summaries the module can reach) | compiler id |
| closure, vtable thunk, drop/clone/equality glue, tables (`ms_tables_<hash>`) | `mod_key` and `dep_hash` | compiler id |

- The compiler id is a hash of the `ms` binary, which embeds the standard library (`ms_cache_compiler_id`). So any edit to a bundled module, generic or not, misses every unit, today and after `List` and `String` move there. Users never see this; a compiler developer does.
- A user generic body edit misses each unit that can reach it: 25 of 339 on ms1 (measured, `json_compact`).
- Follow-up, not this PR: an instance as a unit of its own, keyed by (generic body hash, type arguments' identity). It needs an instance name that is stable across units. Hypothesis, not measured.

### Keys

A unit's object key is `sha256("ms-unit-v1", "object", …)` over:

- compiler id, Cranelift id, target triple, module id, whether it is the entry;
- for a user module: `mod_key` and its `dep_hash` (a bundled module is part of the compiler id);
- the build settings that reach the passes (`optimize`, `unchecked`, `count_ops`, `poison_slots`, `wide_leaves`, the `MS_OPT_OFF` list);
- the linker names of its wanted functions, ascending.

Precision, measured on ms1 (misses of 339 objects, before and after are the same set for user files, since the per-file path already keyed this way):

| Edit | Misses |
| --- | --- |
| comment in `lexer.ms` | 1 |
| body of a private function | 1 |
| new exported function in `lexer.ms` | 102 (every importer: `mod_key` reads the export list) |
| generic body | 25 after, 26 before |

- New loss: a one-file program used to hit when an edit left its optimized MIR unchanged (a comment). Now that file's unit misses: one unit of opt + emit (6 ms above), against 30 ms of lowering and optimizing paid every build before.
- The MIR-canonical hashing in `src/cli/cache_keys.c` (`hash_inst_canon`, `hash_ty_canon`, `*_def_canon`, about 700 lines) is no longer used by this path. It stays for Release and for test builds until the Stages below.

### What a cached unit hands on without being lowered

Two small entries in the link bucket of the cache, both text:

- **Needs**, beside the object, under the object key: the unit functions this unit, as wanted now, calls in other units (module id and linker name). Exact: it is what lowering recorded, tables and glue included.
- **Calls**, per module, under `sha256("ms-unit-v1", "calls", module identity, settings)` with no wanted set: for each function the module has ever been lowered with, the unit functions its code reaches (through private instances and closures), found by walking `MI_FUNC` references and `capture_closers` in the lowered MIR (`unit_note_calls`).

Why two: the object key holds the wanted set, which depends on what the callers need. `@std/os/fs.ms` and `@std/string.ms` import each other, so with needs alone neither key can be formed until one is lowered; calls are keyed without the wanted set and are read first.

### Settling (`units_settle`)

1. Start from `main`. Follow calls transitively (`unit_reach`); each unit function reached in another module is marked wanted there.
2. Look up each unit by its key, importers first (`units_rank`: postorder of imports plus prelude). A hit hands on its needs, which can only add wanted functions that calls did not know (a table's method); the affected unit is looked up again.
3. When no lookup is pending, lower the highest-ranked unit without an object, store its needs and calls, and go to 2.
4. Objects link in module order, so the binary is the same whatever the cache held (test: `cache_run` 1d compares a build from cached units with a `verify` build).

- Calls only ever under-report (they omit what tables call), so step 1 never wants a function the program does not need: the wanted sets are the least fixpoint, a function of the program alone.
- The wanted sets are right only if the calls key (`unit_hash`) holds everything lowering reads: the same inputs as the object key, less the wanted names. A missing input shows as an object mismatch under `MS_CACHE=verify`.
- Damaged entries heal (test: `cache_run` 1d). A needs entry carries its count and is a miss when cut short. A call to a name no module has is wanted but not lowered, since no code refers to it. A lowered unit rewrites any call record that differs from what it just found.
- Two builds sharing a cache may each rewrite a module's calls; the loser's records are found again on its next lowering. Speed only.
- `MS_CACHE=off`: no entries are read; units are lowered in rank order and re-lowered when asked for more (ms1: 347 lowerings for 338 units). `MS_CACHE=verify`: every unit is lowered and its needs and object compared with the stored ones.
- A module without a `mod_key` has no key and is always lowered.

### Limits of this PR

- `ms test`, `ms bench` and `MS_UNITS=1` keep the whole-program path.
- Release takes the same path as before. The `opt_lastuse.c` fix reaches it only where a drop was placed before `depth.enter`, which the verifier rejects.
- Lowering errors: a unit lowers what `main` reaches, as Release always has. The per-file path also lowered functions referenced only from unreached code.

## Components touched

| Component | Change | Test |
| --- | --- | --- |
| `src/cli/units.c`, `units.h` (new) | units, keys, needs, calls, settling | `cache_run` 1, 1b, 1c, 1d; `conform` |
| `src/cli/backend.c` | per-file Debug driver removed (−190 lines) | `ctest` |
| `src/cli/objects.c` | a unit can arrive already keyed and looked up | `cache_run` |
| `src/compiler/lower/lower_file.c`, `lower_func.c` | `ms_lower_unit` lowers a wanted set and reports needs; bundled functions are unit functions | `conform`, `count-check` |
| `src/compiler/lower/lower_scope.c` | a closure's trace name is its function's display name, not its linker name | `tests/lang/closures/testfaultsourcelocations-21` |
| `src/compiler/opt/opt_lastuse.c` | a drop placed at function start follows `depth.enter` (latent: any unit function that keeps its depth check) | `tests/checks/ownership-counts/close_failure_partial_record.ms` |
| `src/compiler/check/imports.c` | `ms_check_is_prelude_module` is public (ranking) | `ctest` |
| `cmake/CacheRun.cmake`, `cmake/targets/cli.cmake` | hit counts include bundled units and assert `1 lowered`; section 1d | `cache_run` |

## Alternatives considered

- **Do nothing**: keeps 30 ms of redone work on a one-file edit and 1.1 s on an ms1 `main.ms` edit; the table above is the cost.
- **A standard-library unit defines every function of its module**: no wanted sets, no calls entry. Measured: hello then pulls HTTP code through the import closure (lower 19.5 ms, opt + emit 88 ms, lld 75 ms against 0.1, 1.5 and 26). The first two are paid once per compiler; the `lld` cost is paid every build, with `--gc-sections` already on.
- **Needs only, lower one side of an import cycle to break it**: measured on ms1, a `lexer.ms` edit then lowered 3 modules and probed hundreds of partial wanted sets.
- **Remember last build's wanted sets as a hint**: a set that was once wanted stays wanted after its caller stops calling it, so the binary would depend on build history.
- **Make calls exact by attributing table needs to functions**: which tables a unit has depends on the whole wanted set, not on one function. Needs already cover it exactly.

## Stages

1. This PR: Debug program builds. Gates: `conform`, `ctest`, `lint`, `count-check` unchanged, `MS_CACHE=verify`, CI on all six platforms.
2. Dropped: tests and benches as units was built and measured at +67 lines for 65 ms per test edit and a slower cold build ([losses](../wiki/compiler/compiler-line-cuts-that-measured-as-losses.md)). `ms test` keeps the whole-program path.
3. Release keyed before lowering: owner decision, with the precision loss in seconds on ms1. Unlocks deleting the MIR-canonical hashing.
4. `ms_cli_link_manifest_key` reads stored object digests instead of hashing every object (576M of 3.6G instructions on an ms1 edit).
