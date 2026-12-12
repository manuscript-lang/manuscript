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
- No forwarding layers (2026-12-12 sweep): a public fn calls the extern or the real implementation, never a `@std/internal/*` fn whose body is only `return other(same args)` with one caller (`os.groups` once went through `msstd_process_groups` to `sys_groups`; `crypto/asym.ms` was nothing but forwards to `ms_*`). Internal fns stay when they hold logic, name a magic opcode (`fs_file_chmod` passes op 5), or serve several callers.
- Shared helpers: errors from `@std/internal/runtime/errors.ms` (`invalid_input()`, `invalid_data()`, `limit_exceeded()`) and Int-to-C conversions from `@std/internal/c/int.ms` (`to_cint`, `to_csize`, `to_u8`); import them, never copy per file.
- One declaration per C symbol: an `extern fn`, `extern type` or C constant that a second module needs is exported from its owner and imported, never declared again. C `long` conversions in `@std/internal/c/long.ms`. `grep -rhoP "^(export )?extern fn \K\w+" src/stdlib | sort | uniq -d` lists only the allowed repeats: platform alternates (`c/posix_*.ms`), typed views of one `void*` API (`OPENSSL_sk_value`, `msstd_sh_add`, `msstd_decimal_parse`), and the public `c.ms`/`core.ms` keeping their own private copy.
- Scratch C buffers: a one-function buffer is `scratch(count)` (zeroed `CMemory[UInt8]`, freed at scope exit) with `memory_prefix(buf, written)` from `@std/internal/c/bytes.ms`; secrets use `secret_memory(count)` (`@std/internal/crypto/crypto.ms`, wipes on close). Never pair raw `malloc`/`free`. Only `fn move T.close() Void!` runs at scope end; other `move close` shapes are compile errors (#8697; a `close() Void` silently never ran). Bind a resource Result with `?` or `if x := r`, never `var x = r.get()` (copies and double-closes). `panic` inside a `CMemory` method in `@std/c.ms` hit an internal compiler error.
- Tables as data: a constant `List` indexed by a dense key is as fast as a `match`; a `Map[String, _]` beat a long string `match`; a `Map[Int, Int]` lookup cost ~3.5x a `match` over sparse Int keys, so keep those as `match`. Measure with callgrind before converting.
- Numeric binary I/O: use `Bytes`/`BytesBuilder` numeric methods (`uint16_be`, `append_int64_le`, `uvarint`...), not manual shifts.
- Verification: run `ctest --preset ci`, `make conform`, `make docs-check`, and `make cancel-sweep` / `make leak-check` for lifetime/park changes; dispatch macOS/Windows `ci.yml` for platform-sensitive runtime changes.
