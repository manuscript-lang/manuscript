# `extern fn` speaks the C ABI

* Status: **Proposed** (2026-12-06, checked against `8f20a406`). Revision 5 (explicitness audit: no aliases, no implicit errno, no implicit struct layout, no implicit callback coercion, no linker stubs). Pressure-tested against sqlite, zlib, curl, OpenSSL, epoll, io_uring, pthreads, Metal (`objc_msgSend`), CoreFoundation, kqueue, Win32 and COM ([pressure test](c-abi-externs-pressure-test.md)); examples need the proposed extern rules (varargs, `Ptr`), so they do not check on main yet; two skeptical reviews applied (frozen Cranelift shim, optional layout, callback threads, faults through C, linking).
* Authors: Claude for [Chinmay](https://github.com/chinmaymk)
* Implementation: not yet implemented
* Direction (Chinmay, 2026-12-05): "just make existing extern work with c, including struct abi"; "the only thing we need to worry about is not freeing memory that c calls allocate"; "we have move hold etc"; "we can have c style types"; "just call it cstr"; "do most natural thing for manuscript, we already have os detection, we don't need comments"; "if it's a ptr it should say so in code".

## Summary

- Problem: a user `extern fn` passes runtime values, frees C handles as runtime objects and leaves small ints unwidened; varargs, structs, function pointers, errno, callbacks and library linking are missing.
- Change: user externs use the platform C ABI with C-style types from `@std/c.ms`; every pointer is an explicit `Ptr`; ownership lives in ordinary types with `close`; per-OS code is plain `os()`/`arch()` branches; libraries are named in `ms.toml`; one MIR classifier serves both backends.
- Decision requested: `...` varargs, `Array[T, N]`, `extern NAME Type` globals.

## Motivation

```manuscript
extern type File

extern fn fopen(path, mode String) File

extern fn fclose(file File) Int32
```

- `path` crosses as `MsString*`; a String result is an out-pointer (verified `emit_llvm.ms:4881`).
- An extern type is a runtime object: scope end calls `msrt_obj_drop(FILE*)` (verified `emit_llvm.ms:5324`, `needs_drop.ms:70`).
- No `signext`/`zeroext` in either backend; x86-64 and Apple arm64 callees assume the caller widened.
- Records, `var`, `Optional` are rejected (`ms check`: "extern result has type Div, which cannot cross the native boundary").
- `open(path, O_CREAT, mode)`, `fcntl`, `ioctl` are variadic; Apple arm64 passes variadic arguments on the stack, so a non-variadic declaration is wrong there.
- Record layout already matches C for numeric fields (`shape_image.ms:85`, `cl_abi.ms:362`); only passing differs.

## Proposed solution

```manuscript
import CChar, CInt, CUInt, Ptr, null_ptr, pointer_to from "@std/c.ms"

extern type Sqlite3

extern fn sqlite3_open(path Ptr[CChar], db Ptr[Ptr[Sqlite3]]) CInt

extern fn sqlite3_close(db Ptr[Sqlite3]) CInt

type Database {
	raw Ptr[Sqlite3]
}

fn move Database.close() Void! {
	if sqlite3_close(self.raw) != 0 { return error(Error("sqlite3_close failed")) }
}

fn open_database(path Ptr[CChar]) Database! {
	var raw = null_ptr[Sqlite3]()
	if sqlite3_open(path, pointer_to(raw)) != 0 { return error(Error("sqlite3_open failed")) }
	return ok(Database(raw))
}

extern fn open(path Ptr[CChar], flags CInt, ... mode CUInt) CInt
```

```toml
[link]
libraries = ["sqlite3"]

[link.macos]
frameworks = ["Metal", "Foundation"]
libraries = ["objc"]
```

- An extern signature is exactly the C signature: every pointer is written `Ptr[...]`, out-parameters included. The compiler converts nothing.
- `extern type Sqlite3` names an opaque C struct; it is only ever used behind `Ptr`.
- Ownership lives in ordinary Manuscript types: `Database` owns the pointer, and its `close` makes it `Closeable`, so scope end closes it once and a use after close is a use after move.
- Manuscript never frees memory C allocated. Calls carry the existing `ffi` effect (lint MSL116).

## Detailed design

### One rule for "user extern"

An extern declared outside the standard library (`Module.is_stdlib`, as `is_user_extern` at `check_project_funcs.ms:395`). The checker sets `is_user` on the function and struct; both emitters read that flag. Stdlib externs keep the table convention until stage 5 moves them, after which the flag goes away.

### `@std/c.ms`

| Name | Meaning |
| --- | --- |
| `CChar`, `CShort`, `CInt`, `CLong`, `CLongLong`, `CSize`, `CSSize`, `CUInt`, ... | distinct number types (not aliases) whose width and sign follow the target; converted only with `.to_int()`, `CLong.from(...)!` and friends, so code that type-checks on one target type-checks on all |
| `Ptr[T]` | raw address; copies; never dropped; may be null (`.is_null()`, `null_ptr[T]()`); no constructor; `.address() UInt64` with no way back; its operations are instructions, so they are called, never taken as function values |
| `.read() T`, `.write(value T)`, `.at(index Int) Ptr[T]` | load, store, offset by elements; `T` a C type. There is no cast: a pointer's type never changes |
| `.load_acquire()`, `.store_release(v)`, `.fetch_add(v)` on integer `Ptr` | atomics (io_uring rings, flags shared with C threads) |
| `pointer_to(var place T) &Ptr[T]` | address of a C-typed local, field or extern global; written only as an argument of the call that uses it, because a `var` place is lent through a slot for one call (found implementing stage 1b) |
| `fn hold Bytes.pointer() &Ptr[UInt8]`, `fn hold List[T].pointer() &Ptr[T]`, `var` forms | element address for C buffers, `T` a C type; empty is null |
| `CStr`, `c_str(text String) CStr!`, `fn hold CStr.pointer() &Ptr[CChar]` | owned NUL-terminated copy; an interior NUL is an error naming the offset |
| `text_at(p Ptr[CChar]) String!` | copies a C string; null or not UTF-8 is an error; C memory untouched |
| `CWStr`, `c_wstr`, `wide_text_at` | UTF-16 forms for Windows `W` APIs |
| `CFn[F]`, `c_fn(f) CFn[F]` | C function pointer of function type `F`, made explicitly from a top-level function; called with `.call(...)` |
| `CErrno[T]` (`.value T`, `.errno CInt`), `CLastError[T]` (`.value`, `.code UInt32`) | written as an extern's result type: the call returns C's result together with `errno` / `GetLastError` read right after it |

`@std/os/system.ms` gains `arch() Arch` beside `os() Os`. Compiler support: the C number types, `Ptr` methods, `pointer_to`, `CFn`, `CErrno`/`CLastError`, and `os()`/`arch()` as constants; the rest is Manuscript code.

### Types that cross

| Manuscript | C |
| --- | --- |
| sized numbers, C number types | same width; narrow ints extended per target |
| `Bool` | `_Bool` (declare `CInt` for C `int` flags) |
| `Ptr[T]` (any `T`; read and write only for C types), `CFn[F]` | pointer; may be null, checked with `.is_null()` |
| `extern type T { fields }` of the above, `Array[T, N]` fields | `struct` by value, fields in declaration order with C alignment; never reordered |
| `CErrno[T]`, `CLastError[T]` (result only) | `T`, plus the error read after the call |

Rejected, naming the `@std/c.ms` conversion: String, List, Bytes, Map, enums, plain `fn` types, `Optional`, `var`/`move`/`hold` parameters, an `extern type` by value, `long double`, `__int128`, bitfields, SIMD vectors. Unions: one `extern type` per member, and one extern declaration per variant the code passes (`bind` with `Ptr[SockaddrIn]` or `Ptr[SockaddrIn6]`, renamed on import); a union field inside a struct is the member the program uses (`epoll_data` as `UInt64`). Integers in pointer slots (`SQLITE_TRANSIENT` is `-1`, `void* user_data` indexes): declare that parameter `CIntPtr`, in the extern and in the callback type. Packed structs: split fields to keep natural alignment (`epoll_event` on x86-64: `events UInt32, data_low, data_high UInt32`).

### Language additions

- `extern type T { fields }`: a C struct (today an extern type with fields is rejected). Plain `type` records never cross, so a Manuscript record's layout stays free to change.
- A generic extern is allowed when every type parameter appears only under `Ptr` (or `TypeDesc`, `CFn`), since C sees one pointer whatever `T` is: `extern fn qsort[T](base Ptr[T], count, size CSize, compare CFn[fn(Ptr[T], Ptr[T]) CInt]) Void`. This replaces `void*` and every cast.
- Varargs: `... name Type` after the fixed parameters, one fixed type per variadic position. Only promoted types are allowed there (`CInt`, `CLong`, `CDouble`, `Ptr`); `Float32`, `Int8`, `Bool` are rejected, so C's default promotions are written, not implied. Another combination is another declaration (renamed on import).
- `extern NAME Type`: a C global (`stderr`, `environ`, `_NSConcreteGlobalBlock`); reading it loads the symbol; `pointer_to(NAME)` is its address.
- `Array[T, N]`: `N` a literal or constant; inline, fixed length, bounds-checked indexing, iterable, `.pointer()`; `Clonable` when `T` is.

### Ownership lives in Manuscript types

- An extern is a plain C call: no modes, no conversions, no ownership. `Ptr` is raw and copies freely.
- A pointer C hands over is owned by the Manuscript type that stores it. A type with `fn move T.close()` is `Closeable`: scope end calls the C free function once; `move`, borrows and use-after-close checks then work as for any resource.
- A pointer C keeps (`stdin`, `sqlite3_db_handle`) is stored in a type without `close`, or held as a bare `Ptr`.
- User `extern type` gets no drop glue and cannot be a value, so the runtime never frees C memory.
- `.pointer()` and `pointer_to` return `&Ptr`, an ordinary borrow: storing it in a record or returning it is rejected (verified: "`x` is a view of another value, not an owner, and cannot be moved here"), and escaping it takes an explicit `.clone()`. Once given to C, nothing tracks it.

### Runtime calls use the same ABI

Goal (Chinmay, 2026-12-06): "we should be able to replace runtime calls with this abi". Today 755 runtime natives go through a separate convention: a generated table (`compiler/natives/`, 19 `NS_*` kinds) that `mir/described.ms`, `emit_llvm.ms`, `emit_cl` and `own/park.ms` read. Each kind becomes something written in the stdlib:

```manuscript
extern fn msrt_list_reverse[T](list Ptr[List[T]], elem Ptr[TypeDesc[T]]) Void

fn var List[T].reverse() Void {
	msrt_list_reverse(pointer_to(self), type_desc[T]())
}
```

| Today (table kind) | With this ABI |
| --- | --- |
| `NS_VALUE`, `NS_OUT_SCALAR` | number parameter; `Ptr[T]` out-parameter from `pointer_to` |
| `NS_STR_IN`/`MUT`, `NS_VEC_*`, `NS_MAP_*`, `NS_ADDR_*` | `Ptr[String]`, `Ptr[List[T]]`, `Ptr[Map[K, V]]` from `pointer_to(var place)`; the extern is generic in `T` (allowed when type parameters appear only under `Ptr`) |
| `NS_ELEM_DESC`, `NS_KEY_DESC`, `NS_VAL_DESC`, `NS_VALUE_DESC` | `type_desc[T]() Ptr[TypeDesc[T]]`, the descriptor the compiler already emits, typed by `T` so the wrong one does not check |
| `NS_SHAPE`, `NS_TREE_CTOR` | `shape_of[T]() Ptr[Shape[T]]`, typed the same way |
| `NS_ERR_SLOT`, `status`, `status_words`, `domain` | the C `UInt8` status is the result; the stdlib body turns it into `Error` with an ordinary function |
| `NS_CMP_FN` and closures the runtime calls | `task_fn(f) TaskFn[F]`: a closure as the runtime's `{code, env}` pair, for C that calls back on the calling task only (hypothesis: matches the runtime closure layout; verify in stage 5) |
| `method`, `borrows`, `keeps` | the stdlib wrapper's own signature (`hold`, `move`, `&`) |
| `leaf` (no unwinding test) | every extern call is followed by the unwinding-byte test (one load and branch, never taken for plain C); measured before the switch |
| `inline_op` fast paths | the stdlib declares `List`, `String`, `Map` as `extern type`s whose fields are their frozen C headers (`List[T] { data Ptr[T], length, capacity Int }`, `layout.h`), so fast paths are Manuscript bodies reading fields, inlined by the optimizer; each replaced op is benchmarked against today |

The `// ms-sig:` blocks go away. A one-time conversion turns each into an ordinary `extern fn` in `src/stdlib/internal/`, so the language specifies the runtime ABI: the Manuscript declaration is the contract and the C runtime implements it. `tools/gen-abi.ms` stops generating `NativeSig` tables. A Manuscript check in `make repo-check` verifies each C prototype in the headers against its Manuscript declaration (types and arity, no comments), so the C side cannot drift. Deleting the now-unused comment lines from the headers is a C edit: it waits for the owner to lift the freeze for comments. When the last module moves, `compiler/natives/`, both `described.ms` and the `is_extern_direct` branches are deleted; every extern, runtime or not, goes through `CSig`.

### Per-OS code is ordinary code

- `os()` and `arch()` are constants of the target being built. A branch on them (`if os() == Os.Linux { ... }`) is type-checked for every target but compiled only for the one it names; an extern called only in another target's branch is never declared or linked. This is a language rule, written in the docs, not an optimization.
- A struct that differs per target is two records and two externs, picked by a branch.
- One C symbol with several signatures (`objc_msgSend`, `fcntl` forms) is one `extern fn` per module, renamed on import: `import objc_msgSend as send_size from "./objc/size.ms"`. The emitters declare the symbol once and call it with each signature.
- `ms check --target all` checks every target's branches.

### Linking (`ms.toml`)

- `[link]` and `[link.linux|macos|windows]` list `libraries`, `frameworks` (macOS) and `paths`. A package's list applies to the externs it declares.
- Linux: `-l` and `-L` for user libraries with `--allow-shlib-undefined`; the glibc 2.28 floor covers only the program's own references.
- macOS: listed libraries and frameworks resolve against the real SDK (`[link.macos] sdk`, else `xcrun`); Windows: against real import libraries on `paths`. The linker binds each symbol to the library that defines it and reports duplicates; no generated stubs, no dynamic lookup.

### Callbacks and threads

- `c_fn(f)` makes a `CFn[F]` from a top-level function that the checker verifies is thread-free: its body uses only C types, `Ptr`, `CFn` calls, user externs and other thread-free functions (inferred like effects). It compiles without the stack-region prologue and without runtime calls; a fault in it reports and aborts (134) without unwinding through C frames; it saves and restores `errno`.
- So a callback runs on any thread (qsort, sqlite, pthreads, dispatch, Metal handlers, audio) and never faults, parks or is cancelled through C frames. It returns results through C memory; Manuscript reads them after the call, or waits on a C primitive inside `promise(...)` for foreign threads.
- A function that is not thread-free cannot become a `CFn`: "compare uses String, which needs the runtime; C may call it on any thread. Use C types and Ptr, and return results through memory".
- A promise stays on the thread it started on; code outside `promise` stays on its thread. `main` runs on a runtime thread, not the process main thread (`entry/start.c:349`), so AppKit UI is out of scope; Metal compute is not affected.

### errno

- Only an extern declared with a `CErrno[T]` or `CLastError[T]` result reads the error, immediately after the call instruction: `extern fn open(path Ptr[CChar], flags CInt) CErrno[CInt]`, then `r := open(p, f)` and `if r.value < 0 { ... r.errno ... }`. Nothing is read anywhere else.
- Windows: Manuscript links ucrt; a DLL built against another CRT has its own `errno`. Documented.

### Lowering

- `compiler/mir/src/c_call.ms`: `classify(module, target, sig) CSig` gives each argument's parts, extension, `sret`, by-reference and stack placement, and variadic positions. Rules: SysV x86-64 (`al` for varargs, >16-byte structs on the stack), AAPCS64 (HFA counting nested records and arrays, >16 bytes by reference, Apple: varargs on the stack, natural stack packing, caller extension), Win64 (only 1/2/4/8-byte structs in registers, varargs floats duplicated).
- LLVM emits every `CSig` directly. The frozen Cranelift shim (`cranelift.h:95`) cannot mark `sret`, stack structs or `al`, so for a `CSig` that needs them the compiler emits a small LLVM adapter with a pointer-only signature that Cranelift calls; the classifier is still the single source.
- `CFn` thunks and `Ptr` operations are MIR functions and ops. `Array[T, N]` appears in shapes as N flattened fields, so the runtime needs no new shape kind.

### Limits, documented

- 512 KB task stacks (`layout.h:22`): deep C reports a stack overflow.
- Blocking C stalls its isolate: run it in `promise(...)`.
- COM methods returning structs (hidden pointer after `this`) and SIMD by value: not supported in this proposal.
- C `stdout` and Manuscript `print` buffer separately.

## Components touched

| Component | Change | Test |
| --- | --- | --- |
| `compiler/syntax` | `...` parameters, `extern NAME Type`, `Array[T, N]` | parser tests |
| `compiler/hir` | crossing table, `is_user`, thread-free check, `os()`/`arch()` constants, `CErrno` | `hir_extern_test.ms` |
| `compiler/mir` `c_call.ms`, `lower.ms`, `needs_drop.ms` | classifier, thunks, `Ptr` ops, errno save | `c_call_test.ms` per target |
| `compiler/emit`, `compiler/emit_cl` | user externs from `CSig`; Cranelift adapters | conformance on both backends |
| `compiler/project`, `compiler/link` | `[link]` in `ms.toml`; library and SDK paths | link tests per OS |
| `src/stdlib/c.ms`, `src/stdlib/os/system.ms` | the table; `arch()` | conformance |
| `tools/gen-abi.ms`, `src/stdlib/**`, `compiler/natives`, `own/park.ms` | runtime calls as C-ABI externs; table deleted | conformance, `bench/perf` |

Conformance, all six platforms: sqlite3 open/close/step, `open` with `O_CREAT`, `div`, `getenv`, `qsort` with `CFn`, `pthread_create` signalling a pipe, `CErrno` after a failed `open`; macOS `objc_msgSend` to `NSProcessInfo` and the Metal device name; Linux `epoll`; Windows `CreateFileW` and `GetLastError`.

## Compatibility

- User externs no longer accept String, List, Bytes, plain `fn`, `T!E` or an `extern type` by value (it becomes `Ptr[T]`). The repo has one user extern (`bench/perf/codecs/json-failure/main.ms`, `Int` result): unaffected.
- Runtime and C files: unchanged. Stdlib externs keep the table convention until stage 5 moves them.

## Alternatives considered

- Do nothing: only number-only functions work, and a C pointer in an extern type is freed by the runtime.
- `extern "C"` form or `// ms:` lines: owner rejected both; modules, `import as`, `os()` and `ms.toml` already cover symbol, target and link.
- Implicit `String`-to-`char*`: hidden copies and a text policy at every call.
- Callbacks with full runtime access: need a task stack on foreign threads and fault/cancel handling through C frames, which the frozen runtime cannot give.

## Stages

1. `is_user`; aliases; `Ptr` and opaque `extern type`; no drop for user extern types; widening; `CErrno`. Gate: conformance, both backends.
2. `c_call.ms` and Cranelift adapters; `extern type` structs, varargs, `os()`/`arch()` constants. Gate: per-target tests, `open`, `div`, `epoll`.
3. `@std/c.ms`, `c_fn` with the thread-free check, `[link]`. Gate: sqlite3, `qsort`, `objc_msgSend`, `pthread_create`.
4. `extern` globals, `Array[T, N]`. Gate: `sockaddr_un`, Metal, Win32.
5. Runtime natives move to C-ABI externs one stdlib module at a time (`type_desc`, `shape_of`, `task_fn`); then the native table, `described.ms` and the per-backend native branches are deleted. Gate per module: conformance plus `bench/perf` within noise of the dated baseline.

## Open questions

1. `Array[T, N]` is the first type with a number parameter. Recommend: accept; it is general, not C-only.
2. `extern NAME Type` for C globals (`stderr`, `environ`). Recommend: accept; it reads like a constant without a value.
3. AppKit UI needs the process main thread, which only a runtime change can give. Recommend: out of scope while C is frozen.
