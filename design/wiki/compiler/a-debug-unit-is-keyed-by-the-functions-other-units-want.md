[Wiki](../index.md) › [Compiler and build](index.md)

# A Debug unit is keyed by the functions other units want

Verified: in a Debug program build every module, bundled ones too, is a unit with its own object (`src/cli/units.c`). The object defines only the non-generic functions other units call in it (its *wanted* set), and its key is the module's identity (`mod_key`, `dep_hash`; the compiler id for a bundled module), the build settings and the wanted names. A unit whose object is cached is not lowered.

- The wanted set of a module depends on its callers, and bundled modules import each other (`@std/os/fs.ms` and `@std/string.ms`). So two cache entries exist. **Needs** sit beside the object and are exact for that wanted set. **Calls** are per module, keyed without the wanted set, and list what each function's code reaches; they are followed from `main` before any object is looked up. Without calls, a cycle of cached units cannot be keyed until one is lowered.
- Calls may only under-report (they leave out what a unit's tables call). Then the wanted sets are the least fixpoint and the binary does not depend on what the cache held. Never put a guess or last build's set into calls.
- Anything that changes what lowering makes of a module must be in `unit_hash`. The whole-program key hashes optimized MIR and forgives a missing input; this key does not.
- What two units must agree on is decided from the signature alone, on the export and on its `ML_IMPORT` alike: the linker name, parameter modes, and the pointer an array result is written through (`mir_array_results`). A fact read from a body (cannot fault, returns a view) is not available across units; lowering that leaned on one was wrong for a callee that faults (`b = f(b)` on a `var` parameter wrote the consumed value back).
- Do not compare two executables written under different file names: a Mach-O UUID hashes the output's name (`cache_run` on macOS, #8711).
- Objects link in module order, not in the order units were found, which follows the cache.
- Generic instances, closures, thunks and glue belong to the unit whose code uses them and have no key of their own: `dep_hash` covers them for a user module, the compiler id for a bundled one.
- A function that keeps its `depth.enter` (any function that calls into another unit) is now common. A pass that inserts at the start of the entry block must use `mir_entry_insert_at` (`opt_lastuse.c` did not).

Apply when: changing `src/cli/units.c`, `ms_lower_unit`, what a unit function is (`is_unit_function`), or a pass that inserts at a function's start.
Evidence: [a-unit-per-module-in-debug.md](../../proposals/a-unit-per-module-in-debug.md), [units.c](../../../src/cli/units.c), [lower_file.c](../../../src/compiler/lower/lower_file.c).
Verify: `ctest --preset ci -R cache_run` (sections 1 to 1d): an edit reports `1 lowered`, and `MS_CACHE=on`, `verify` and `off` give the same executable.
