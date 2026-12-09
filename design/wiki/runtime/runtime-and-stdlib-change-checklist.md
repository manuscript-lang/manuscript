[Wiki](../index.md) › [Runtime](index.md)

# Runtime and stdlib change checklist

Verified: core rules for `src/runtime/`, `src/abi/`, and `src/stdlib/*.ms`.

Apply when: changing `src/runtime/`, `src/abi/`, `src/stdlib/*.ms`, or lowering that changes execution.

## C runtime and ABI

- The runtime is C under `src/runtime/` (`core`, `entry`, `io`, `std`, `sys`) over `src/abi/`, compiled into `ms` and the runtime archive (`cmake/targets/`). Values have one owner and move; never restore shared references or refcounting.
- Trace admission -> acquisition -> delivery -> scope exit/cancellation -> close. Keep blocked I/O interruptible across Linux, macOS, and Windows (stdio reads/writes need not cancel); anonymous Windows pipes use `PeekNamedPipe` / `MS_IO_WATCH_ALWAYS` polling rather than blocking the scheduler thread.
- Keep `src/stdlib/*.ms` extern signatures and C ABI types/layouts in step (`src/abi/README.md`). Remember compiler ABI traps: a generic extern gets its type descriptor after the operand holding `T` (a shape table first for `msstd_` natives); leaf layout aligns each field independently (`u8` presence + `i64` for `OptInt`); string buffers have no trailing NUL (never read offset `end`).
- Natives that post failures use `; err: ErrOut` (`ms_fault_built` frees builders on noreturn faults); `Signal` maps portable enum ordinals to host signals.
- Tests must announce readiness instead of sleeping to order events (except where elapsed time is the behavior under test).

## Standard library (`.ms`)

- Module order: imports, public API (each `type` directly followed by its receiver methods), private helpers at the bottom (`tools/stdlib-rules.ms`). Every public `type` and `fn` needs a doc comment (`make docs-check` / `make docs-coverage`).
- Ownership & errors: mutation requires `fn var`, `.clone()` makes deep copies (`Clonable`), native resources are not `Clonable` and implement `move fn close() Void!`. Absence is `T?` (`null`), invalid external data is a result (`T!`, always failing with `Error`), violated preconditions fault with operation, argument, and valid range.
- Naming & modules: one spelling per operation (`to_string()`, never `format()`); mutators use verbs (`set`, `add`, `remove`), copies use past-tense/noun names; avoid `from_` prefixes on constructors (`rat_of_int`); `@std/internal/*` holds private natives; `src/stdlib/core/` embeds as `@std/core.ms` and `@std/string.ms`.
- Collections & intrinsics: `Map`/`Set` require `Hashable` keys; `<Type>Operations` and integer-family interfaces live in `src/stdlib/core/intrinsics.ms`; `make repo-check` rejects exported `next`/`receive`/`feed`/`write_bytes` outside stream modules (`tools/stream-names-allowed.txt`).
- Shared helpers: common errors come from `@std/internal/errors.ms` (`invalid_input()`, `invalid_data()`, `limit_exceeded()`, ...) and Int-to-C conversions from `@std/internal/c_int.ms` (`to_cint`, `to_cuint`, `to_csize`, `to_u8`); import them instead of adding a per-file copy (2026-12-09: ~70 copies removed).
- Scratch C buffers (2026-12-09): a buffer that lives for one function is `scratch(count)` (zeroed `CMemory[UInt8]`, freed at scope exit) and its result is `memory_prefix(buf, written)`, both from `@std/internal/c_bytes.ms`; secrets use `secret_memory(count)` from `@std/internal/crypto.ms`, which wipes on close. Never pair raw `malloc`/`free` for these. Long-lived C state (zlib streams, AES runs, HTTP/2 nodes) keeps its own owner type. Only `fn move T.close() Void!` runs at scope end; any other `move close` shape is a compile error since #8697 (a `close() Void` silently never ran, so CMemory and `dl.Library` leaked until 2026-12-09). Bind a resource Result with `?` or `if x := r`, never `var x = r.get()`, which copies the resource and closes it twice. Calling `panic` inside a `CMemory` method in `@std/c.ms` hit an internal compiler error, so the helpers live in `c_bytes.ms`.
- Tables as data (2026-12-09, after module constants became static in #8639): a constant `List` indexed by a dense key is as fast as a `match` (HTML `ATOM_NAMES`), and a `Map[String, _]` beat a long `match` on strings (HTML SVG case tables, 5.7% fewer instructions on SVG input). A `Map[Int, Int]` lookup cost about 3.5x a `match` over sparse Int keys (generic `msrt_map_get`), so sparse Int tables (`atom_short`, `atom_long`) stay `match` until map lookups get cheaper. Measure with callgrind before converting.
- Numeric binary I/O: use `Bytes` (`uint16_be`/`le`, `uint32_be`/`le`, `int64_be`/`le`, `uvarint`, etc.) and `BytesBuilder` (`append_uint16_be`/`le`, `append_uint32_be`/`le`, `append_int64_be`/`le`, etc.) numeric methods instead of manual byte shifts or `256` multiplies.
- Verification: run `ctest --preset ci`, `make conform`, `make docs-check`, and `make cancel-sweep` / `make leak-check` for lifetime/park changes; dispatch macOS/Windows `ci.yml` for platform-sensitive runtime changes.
