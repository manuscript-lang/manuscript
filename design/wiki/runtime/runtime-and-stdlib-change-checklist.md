[Wiki](../index.md) › [Runtime](index.md)

# Runtime and stdlib change checklist

Verified: core rules for `src/runtime/`, `src/abi/`, and `src/stdlib/*.ms`.

Apply when: changing `src/runtime/`, `src/abi/`, `src/stdlib/*.ms`, or lowering that changes execution.

## C runtime and ABI

- The runtime is C under `src/runtime/` (`core`, `entry`, `io`, `std`, `sys`) over `src/abi/`, compiled into `ms` and the runtime archive (`cmake/targets/`). Values have one owner and move; never restore shared references or refcounting.
- Trace admission -> acquisition -> delivery -> scope exit/cancellation -> close. Keep blocked I/O interruptible across Linux, macOS, and Windows (stdio reads/writes need not cancel); anonymous Windows pipes use `PeekNamedPipe` / `MS_IO_WATCH_ALWAYS` polling rather than blocking the scheduler thread.
- Keep `src/stdlib/*.ms` extern signatures and C ABI types/layouts in step (`src/abi/README.md`). Remember compiler ABI traps: a generic extern gets its type descriptor after the operand holding `T` (a shape table first for `msstd_` natives); leaf layout aligns each field independently (`u8` presence + `i64` for `OptInt`); string buffers have no trailing NUL (never read offset `end`).
- Natives that post failures use `MsErr *err` (`src/abi/err_text.h`); `Signal` maps portable enum ordinals to host signals.
- Tests must announce readiness instead of sleeping to order events (except where elapsed time is the behavior under test).

## Standard library (`.ms`)

- Module order: imports, public API (each `type` directly followed by its receiver methods), private helpers at the bottom (`tools/stdlib-rules.ms`). Every public `type` and `fn` needs a doc comment (`make docs-check` / `make docs-coverage`).
- Ownership & errors: mutation requires `fn var`, `.clone()` makes deep copies (`Clonable`), native resources are not `Clonable` and implement `move fn close() Void!`. Absence is `T?` (`null`), invalid external data is a result (`T!`, always failing with `Error`), violated preconditions fault with operation, argument, and valid range.
- Naming & modules: one spelling per operation (`to_string()`, never `format()`); mutators use verbs (`set`, `add`, `remove`), copies use past-tense/noun names; avoid `from_` prefixes on constructors (`rat_of_int`); `@std/internal/*` holds private natives; `src/stdlib/core/` embeds as `@std/core.ms` and `@std/string.ms`.
- Collections & intrinsics: `Map`/`Set` require `Hashable` keys; `<Type>Operations` and integer-family interfaces live in `src/stdlib/core/intrinsics.ms`; `make repo-check` rejects exported `next`/`receive`/`feed`/`write_bytes` outside stream modules (`tools/stream-names-allowed.txt`).
- Safe backing buffers: stdlib collections (`List[T]`, `Bytes`, `BytesBuilder`) wrap opaque `Buf[T]` (`@std/internal/runtime/buf.ms`), never raw `Ptr[T]` or unchecked `raw_at` / `*p[i]` indexing. Every element access inside `buf.ms` goes through bounds-checked `buf_slot_at` / `buf_view_at` (`MOP_BoundsChk`); high-level methods (`equals`, `clone`, etc.) use normal `self[i]`. Keep faultable bounds checks (`buf_slot_at`) separate from `move`-value stores (`ptr_init` in `@std/internal/runtime/mem.ms`) so a bounds fault cannot leak an already-disowned `move` argument.
- No forwarding layers: a public fn calls the extern or real implementation directly, never a single-caller `@std/internal/*` forwarder (keep internal fns only when they add logic, name an opcode, or serve multiple callers).
- Shared helpers: import errors from `@std/internal/runtime/errors.ms` (`invalid_input`, `invalid_data`, `limit_exceeded`) and C helpers/conversions from `@std/internal/abi/c.ms`; never duplicate per file.
- One declaration per C symbol and opaque handle: declare each `extern fn`/constant once in `src/stdlib/internal/abi/` and each opaque C handle in `src/abi/abi.def` (`src/stdlib/internal/abi/types.ms`). Never add `Native*Raw` + `Native*` double-wrappers: hold `raw Ptr[Opaque]?` directly on the owning type (using a minimal 1-field `drop()` owner like `NetSocket` only when a multi-field struct has other droppable fields or a closure captures the handle).
- Stdlib cleanup (`drop` vs `close`): a type never defines both (`lower_types.c` rejects it). Use `fn move T.drop() Void` for stdlib value types (`Buf`, `Table`, `Shared`, `Regex`, non-`Closeable` C wrappers like `DigestHasher`/`ZlibEncoder`/`RawHandle`/`NetSocket`) and internal infallible RAII guards whose fields need no release and whose body calls only non-blocking `extern fn`s/intrinsics (`MatchScratch`, `TaskReadLimit`, `TaskReadsWhole`, `WritePermit`, `TlsCtxGuard`, `CMemGuard`, `ShieldGuard`, `ReadGuard`, `Box`). Use `fn move T.close() Void!` (`Closeable`) for public resources (`FileHandle`, `Subprocess`, `Listener`, `HttpClient`), `StreamSource`/`StreamSink`/`LogTransport` impls, and internal guards that can fail, hold dropping/closing fields, call normal Manuscript functions, or park/block (needing unwind-pause + cancellation shielding). Bind a resource `Result` with `?` or `if x := r`, never `var x = r.get()`.
- Data tables & binary I/O: dense constant `List` and `Map[String, _]` beat long `match`; keep sparse `Int` `match` (3.5x faster than `Map[Int, Int]`). Use `Bytes`/`BytesBuilder` numeric methods (`uint16_be`, `append_int64_le`, `uvarint`) instead of manual shifts.
- Verification: `ctest --preset ci`, `make conform`, `make docs-check`, plus `make cancel-sweep` / `make leak-check` for lifetime/park changes; dispatch `.github/workflows/ci.yml` (`platforms: all`) for platform-sensitive runtime changes.
