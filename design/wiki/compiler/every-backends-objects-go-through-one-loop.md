[Wiki](../index.md) › [Compiler and build](index.md)

# Every backend's objects go through one loop, and LLVM's tables object is made last

Verified: `ms_objects_make` (`src/cli/objects.c`) is the only place that keys units, looks them up in the object cache, runs the misses on the thread pool, verifies (`MS_CACHE=verify`) and stores them. A backend is an `ObjectBackend`: a `key` function, a `begin` hook and up to four steps (`src/cli/backend.c` has three: Cranelift CGUs, per-file Debug, LLVM CGUs). Each step finishes on every missed unit before the next starts, so `link_generate` and `link_finish` run as the two rounds `emit.h` asks for.

- Add a backend, or a kind of unit, by writing its key and steps. Do not copy the loop, the thread pool or the store.
- A step that can only fail from a compiler bug labels its own failure (`internal_unless`: MIR passes, IR text, Cranelift emission). LLVM object steps, library loads in `file_begin` and `llvm_begin`, and the loop's own failures (scratch directory, write, verify) stay plain.
- LLVM's `ms_tables` object (`link_emit_tables_set`) uses the Debug code generator settings (`-regalloc=fast`), which are process-wide. Once LLVM has been switched to them, generating optimized code crashes in `LiveDebugValues` (seen building `tools/ms1` in Release with the tables object assembled first). So it is the last step, after every CGU.

Apply when: changing how objects are cached or emitted in `src/cli`, or adding an LLVM compile with other settings to a build.
Evidence: [objects.h](../../../src/cli/objects.h), [backend.c](../../../src/cli/backend.c), `acquire_options` in [llvm_inproc.c](../../../src/compiler/llvm/llvm_inproc.c).
Verify: a Release build of `tools/ms1/cli/ms.toml` finishes, and its executable is the same bytes cold and from a warm cache.
