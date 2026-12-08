# `extern fn` speaks the C ABI

> Update (2026-12-08): `Ptr.write` and `at` outside call arguments are internal to `@std/c.ms`; `ConstPtr.copy(count)` replaces element loops, and `CMemory`/`CStr`/`CWStr` are opaque. See [the wiki page](../wiki/language/there-is-no-pointer-cast-c-void-pointer-rule-instead.md).

* Status: **Approved (revised)** (2026-12-06, checked against `b4088527`). Stage 1 implemented and verified on all 6 CI platforms (#8294, #8309, #8317, #8330, #8335, #8336, #8339). Skeptical review applied (const/mut pointer split, `CList` cut, `main` `ffi` gate, non-null enforcement, per-target files over constant-`if`, `CLastError` `UInt32`).
* Authors: Antigravity for [Chinmay](https://github.com/chinmaymk)
* Implementation: Stage 1 merged; Stages 2–6 staged below.
* Direction (Chinmay, 2026-12-05/06): reuse `extern`, no `extern "C"`; extern signatures mirror C; safety lives in Manuscript wrappers; never free C memory; no `p.f` pointer field-access special cases; no dangerous operations that undermine Manuscript's safety guarantees; runtime calls move onto this ABI.

## Summary

- Problem: moving `src/runtime/` into Manuscript requires calling OS/libc/OpenSSL/zlib C APIs directly without leaking raw-pointer hazards into safe Manuscript code or adding fragile compiler special cases.
- Change: gate all C FFI on the `ffi` effect (including `main`), split read-only `ConstPtr[T]` from mutable `Ptr[T]`, enforce non-null by default, drop `p.f` and `CList`, and use per-target source files instead of new type-system features.
- Decision: confirm this simplified, safety-preserving plan before Stage 2.

## Safety boundary (preserving Manuscript's guarantees)

Every rule below closes a C memory hazard without inventing a second ownership system or leaking unsafety outside `ffi`:

1. **Strict `ffi` effect isolation**: calling an `extern fn`, any `Ptr`/`ConstPtr` dereference, offset, or cast, `pointer_to`, `bytes_ptr`/`list_ptr`, `.pointer()`, and `c_fn` require `// ms: allow_effect ffi`. Remove the `main` exemption in `src/compiler/check/effects_reach.c` for `ffi` so even entry points must opt in explicitly. Safe Manuscript modules only ever see single-owner, non-`Clonable`, `Closeable` wrappers (`File`, `Socket`, `TlsConn`, `Database`).
2. **Enforced non-null pointers**: `Ptr[T]` and `ConstPtr[T]` are non-null. The checker **rejects** non-null `Ptr[T]`/`ConstPtr[T]` in extern returns, `extern type`/`union` fields, fixed C arrays, and `Ptr[Ptr[T]]` — those must be `Ptr[T]?`/`ConstPtr[T]?`, forcing a `p != null` check before `.read()`.
3. **Immutability preserved (`ConstPtr[T]` vs `Ptr[T]`)**: `ConstPtr[T]` has `.read()`, `.at()`, `.address()`, and no `.write()`. `bytes_ptr(b)`, `CStr.pointer()`, `CWStr.pointer()`, and `const_pointer_to(place)` yield `ConstPtr[T]`; only `list_ptr(var xs)` (for C-layout `T`), `CMemory[T].pointer()`, and `pointer_to(var place)` yield mutable `Ptr[T]` (`p.as_const()` widens `Ptr[T]` to `ConstPtr[T]`; never the reverse).
4. **No dangling pointers into Manuscript memory**: `pointer_to(place)`, `const_pointer_to(place)`, `bytes_ptr(b)`, `list_ptr(var xs)`, and `.pointer()` are only valid inside an `extern fn` call argument (with optional `.at(n)` / `.as_const()` chained on that argument). They cannot be stored or returned, so pointers into stack locals or `List` buffers cannot outlive their owner or survive reallocation. Empty buffers return a non-null aligned sentinel (never `NULL`). Buffers C keeps across calls (e.g. `z_stream`, `iovec`) use `CMemory[T]`.
5. **No integer-to-pointer forging, no alignment UB, no invalid `Bool`**: `p.address() UInt64` is one-way. `read()` and the internal `write()` always use unaligned (`align 1`) loads/stores and normalize `Bool` loads with `!= 0`.
6. **Clear ownership split**: `Ptr[T]`/`ConstPtr[T]` copy freely as untrusted raw C addresses (never freed by Manuscript). Owned C buffers use `CMemory[T]` (single-owner, non-`Clonable`, `Closeable`, zero-initialized via `calloc`, freed in `fn move close()`, bounds-checked `[i]`/`set`/`length`/`to_bytes`, and call-arg-only `.pointer()`).
7. **Callback safety**: `c_fn(f)` accepts only non-capturing top-level functions (C passes state via `void* userdata`). At entry, it checks it runs on the calling worker thread (tracked in TLS on `extern fn` entry) and aborts (`134`) otherwise; pure C-only functions (no Manuscript runtime state/allocations) may run on any OS thread.

## Rules

1. Extern signatures mirror C: one parameter per C parameter, C field names and order. `move`, `hold`, and `var` are errors on extern parameters; Manuscript wrappers carry ownership.
2. `extern type X` is an opaque C type, valid only behind `Ptr`/`ConstPtr`. `extern type X { fields }` is a C struct (C layout, zero-defaulted so `X()` is `{0}`); `extern union X { members }` is a C union; `extern packed type X { fields }` is a packed C struct. Plain Manuscript types never cross.
3. Structs cross by value only up to 16 bytes; larger structs pass by pointer. Neither backend needs `byval` or arm64 `x8` indirect returns.
4. No `p.f` field access on pointers: dereference with `p.read()` (avoiding `Optional.get()` collision on narrowed `Ptr[T]?`) and use ordinary struct field access (LLVM SROA eliminates copies in Release; zero field/method shadowing or checker/LSP special cases).
5. One shared MIR classifier (`mir_c_classify` in `src/compiler/mir/mir_c_abi.c`, `c_classify` in `tools/ms1/mir/src/c_call.ms`) decides every crossing across all 4 emitters (C/ms1 × LLVM/Cranelift) and all 4 ABIs (SysV x86-64, AAPCS64 Linux/Win-arm64, Apple arm64, Win64).

## Types that cross

| Manuscript | C |
| --- | --- |
| sized ints/floats, `Int`, `Float`, `Bool` | same width; narrow ints/bools widened per target (`signext`/`zeroext`), `_Bool` normalized with `!= 0` |
| `CInt`, `CUInt`, `CShort`, `CUShort`, `CLongLong`, `CULongLong`, `CSize`, `CSSize`, `CIntPtr` | aliases of their sized int on every supported target |
| `CLong`, `CULong`, `CChar` | distinct ints (Windows `long` is 32-bit; Linux arm64 `char` is unsigned) |
| `Ptr[T]`, `Ptr[T]?`, `ConstPtr[T]`, `ConstPtr[T]?`, `CFn[F]`, `CFn[F]?` | pointer, one word, `null` is `0` (`Ptr[Void]` / `ConstPtr[Void]` for `void*` / `const void*`) |
| `extern type` / `extern union` / `extern packed type` with fields | struct/union by value (≤ 16 bytes) or behind `Ptr`/`ConstPtr` (any size) |
| `[N]T` (only in `extern type`/`union` fields) | `T x[N]` fixed-size C inline array (no general const-generics in the language) |
| `CErrno[T]`, `CLastError[T]` (extern results only) | `T`, plus `errno` (`CInt`) or `GetLastError()` (`UInt32`) captured immediately after the call (`{ value T, code ... }`) |

## `@std/c.ms` surface

Core Manuscript types (`Bytes`, `List[T]`) stay untouched — zero C methods are added to them:

- `Ptr[T]` (mutable, non-null, copies freely): `read() T`, `at(index Int) Ptr[T]` (only as an `extern fn` call argument), `copy(count Int) List[T]` (via `as_const()`), `as_const() ConstPtr[T]`, `address() UInt64`, `equals`, `to_string`.
- `ConstPtr[T]` (read-only, non-null, copies freely): `read() T`, `at(index Int) ConstPtr[T]`, `address() UInt64`, `equals`, `to_string`.
- `pointer_to[T](var place T) Ptr[T]` and `const_pointer_to[T](place T) ConstPtr[T]` — call-argument-only addresses of C-typed places (standard `var` checking, zero return-type overloading).
- `bytes_ptr(b Bytes) ConstPtr[UInt8]` and `list_ptr[T](var xs List[T]) Ptr[T]` (C-layout `T`) — call-argument-only zero-copy bridges in `@std/c.ms`.
- `CStr` / `CWStr` — `c_str(text) CStr!` (rejects inner NUL with offset; stack buffer for short strings), `.pointer()`, `ConstPtr[CChar].decode_utf8() String?`, `.to_bytes()`, `c_wstr(text) CWStr!` + `ConstPtr[UInt16].decode_utf16()`.
- `CMemory[T]` — single-owner, non-`Clonable`, `Closeable` (`c_memory[T](count) CMemory[T]!`, `[i]`, `set(i, v)`, `length()`, `to_bytes()`, `pointer()`, `fn move close()`).
- `c_size[T]()`, `c_align[T]()`, `c_fn(f) CFn[F]` (called like a function).

## Example

```manuscript
// ms: allow_effect ffi
import (
	CChar,
	CInt,
	ConstPtr,
	Ptr,
	c_str,
	pointer_to from "@std/c.ms",
)

extern type Sqlite3

extern fn sqlite3_open(path ConstPtr[CChar], db Ptr[Ptr[Sqlite3]?]) CInt
extern fn sqlite3_close(db Ptr[Sqlite3]?) CInt

export type Database {
	raw Ptr[Sqlite3]
}

export fn open_database(path String) Database! {
	c_path := c_str(path)?
	var db Ptr[Sqlite3]? = null
	status := sqlite3_open(c_path.pointer(), pointer_to(db))
	opened := db
	if status == 0 and opened != null { return ok(Database(opened)) }
	if opened != null { void sqlite3_close(opened) }
	return error(Error(f"sqlite3_open failed: {status}"))
}

fn move Database.close() Void {
	void sqlite3_close(self.raw)
}
```

## Varargs, per-target bindings, and runtime migration scope

- **Varargs**: `extern fn fcntl(fd CInt, cmd CInt, ...) CErrno[CInt]` — variadic args cross with their static promoted C type (`CInt`, `CUInt`, `CLong`, `CULong`, `Int64`, `UInt64`, `Float64`, `Ptr`/`ConstPtr`); bare literals are rejected.
- **Per-target code**: use target-selected source files (`posix_linux_amd64.ms`, `posix_darwin.ms`, `win32.ms` via `ms.toml` target entries) instead of compile-time `if` or intersection type aliases — zero new type-system rules. `extern fn stat(...) CInt from "stat$INODE64"` sets the link name; `[link]` in `ms.toml` lists per-OS libraries/frameworks/paths.
- **Checked OS bindings**: `@std/c/posix.ms` and `@std/c/win32.ms` are verified by a clang-compiled `sizeof`/`offsetof` test on all 6 CI platforms so struct layouts (including arch-specific packing like `epoll_event`) can never drift.
- **Runtime migration boundary**: pure stdlib modules (`json`, `regex`, `http`, `h2`, `ws`, `archive`, `bigint`, `decimal`, `path`, `unicode`, `encoding`) move to pure Manuscript; OS/C-library wrappers (`fs`, `net`, `process`, `terminal`, `signals`, `time`, `crypto`/`tls`, `compress`) move onto this C ABI (using the runtime's blocking pool / non-blocking poller for blocking syscalls so worker fibers are never stalled); a small C core (`src/runtime/entry/`, `src/runtime/core/`, `src/runtime/sys/glibc_*.c`, `spin.h`/atomics, and C global accessors like `environ`/`SIG_IGN`) stays in C underneath.

## Components touched

| Component | Change | Test |
| --- | --- | --- |
| `src/compiler/check`, `compiler/hir` | `ffi` gating (incl. `main`), `Ptr`/`ConstPtr` + non-null checks, call-arg-only `pointer_to`/`bytes_ptr`/`list_ptr`/`.pointer()`, `[N]T` in extern structs, varargs | `tests/diagnostics/types/c-*` |
| `src/compiler/mir`, `compiler/mir` | `mir_c_classify`/`c_classify`, `Ptr`/`ConstPtr` ops, `CErrno`/`CLastError`, `CFn` callback entry | `mir_c_abi`, `c_call_test.ms` |
| emitters (`emit`, `emit_cl` in C and ms1) | C calls, unaligned `read`/`write`, varargs, callbacks, `errno`/`GetLastError` capture | `tests/checks/c-abi` (`c_abi_run` Debug + Release, all 6 platforms) |
| `src/stdlib/c.ms`, `c/posix.ms`, `c/win32.ms` | `@std/c.ms` API and per-target OS bindings | conformance + clang `sizeof`/`offsetof` check on all 6 platforms |

## Alternatives considered

- **`p.f` field places on pointers**: rejected — adds field/method shadowing and special cases across checkers, emitters, and LSP; `p.read()` + normal field access is explicit and LLVM SROA eliminates copies.
- **`CBytes` type, `CList[T]` views, and generic `extern fn`**: rejected — `CMemory[UInt8]` already covers C-owned bytes (and `bytes_ptr`/`list_ptr` give zero-copy I/O without adding C methods to core types); `CList` creates unchecked UAF/aliasing holes; generic externs duplicate `Ptr[Void]` and C's implicit `void*` conversion.
- **Move-only `Ptr[T]`**: rejected — C functions take pointers by value without ownership semantics, forcing `.copy()` spam on every borrowed method; ownership belongs on `CMemory[T]` and `Closeable` wrappers.
- **`os()`/`arch()` constant-`if` + picked type aliases**: rejected — bundles three new compiler/type-system features when per-target source files solve it cleanly with zero language complexity.
- **Structs > 16 bytes by value**: rejected — rare in OS/C APIs and requires `byval` / arm64 `x8` indirect returns in Cranelift.

## Stages

1. **Done**: C structs by value (≤ 16 bytes) across all 4 emitters and 6 platforms. Gate: `mir_c_abi`, `c_abi_run` (ms + ms1), diagnostics fixtures.
2. Strict `ffi` gating (including `main`), non-null `Ptr[T]`/`ConstPtr[T]` + `?`, unaligned `read`/`write`/`at`/`as_const`, call-arg-only `pointer_to`/`const_pointer_to`/`bytes_ptr`/`list_ptr`. Gate: conformance + `c_abi_run`.
3. C int aliases (`CLong`, `CChar`, `CSize`, ...), `CStr`/`CWStr`, `CMemory[T]`, fixed `[N]T` in `extern type`/`union` fields. Gate: conformance on all 6 platforms.
4. Varargs, `CFn`/`c_fn` (non-capturing + thread guard), `CErrno[T]`/`CLastError[T]`, `extern union`, `extern packed type`, `from "sym"`, `[link]` in `ms.toml`. Gate: `c_abi_run` + callback/errno tests on all 6 platforms.
5. Per-target source file selection + `@std/c/posix.ms` and `@std/c/win32.ms` with clang `sizeof`/`offsetof` verification. Gate: all 6 platforms green.
6. Migrate `src/runtime/std/` wrappers one module at a time onto `@std/c.ms`, leaving only `core`/`entry`/`glibc_*`/atomics in C; delete `compiler/natives/`. Gate: full test suite + `bench/perf` within noise.
