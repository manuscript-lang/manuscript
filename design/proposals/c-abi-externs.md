# `extern fn` speaks the C ABI

* Status: **Proposed** (2026-12-06, checked against `8f20a406`; revised for C-style types per Chinmay: "we can have c style types, we don’t need to make everything work"). Examples type-check against stubs of `@std/c.ms`. Skeptical review: direction sound; fixed one user-extern rule, record-field limits, view dangling (views cut), test structs, existing callbacks, thread stealing; stages 3-4 cut to copied strings.
* Authors: Claude for [Chinmay](https://github.com/chinmaymk)
* Implementation: not yet implemented
* Direction: "just make existing extern work with c, including struct abi"; "the only thing we need to worry about is not freeing memory that c calls allocate"; "we have move hold etc" (Chinmay, 2026-12-05).

## Summary

- Problem: a user `extern fn` passes runtime values (`MsString*`, closure pairs), frees C handles as runtime objects, and leaves small ints unwidened, so most C functions cannot be called.
- Change: a user extern uses the platform C ABI and only C-style types from `@std/c.ms` (`CInt`, `Ptr[T]`, C records); `move`, `var`, `hold`, `&` say who owns each pointer; one MIR classifier serves both backends.
- Decision requested: the ownership mapping and the open questions.

## Motivation

```manuscript
extern type File

extern fn fopen(path, mode String) File

extern fn fclose(file File) Int32
```

- `path` arrives as `MsString*`, not `char*`; a String result is an out-pointer (verified `emit_llvm.ms:4881`).
- An extern type is a runtime object word: scope end calls `msrt_obj_drop(FILE*)` (verified `emit_llvm.ms:5324`, `needs_drop.ms:70`). C memory is freed by the wrong allocator.
- No `signext`/`zeroext` on `Int8`, `Int16`, `Bool` in either backend (grep finds none). x86-64 and Apple arm64 callees assume the caller widened.
- Records as values, `var` parameters and `Optional` are rejected (verified `ms check` output: "extern result has type Div, which cannot cross the native boundary", "extern parameter now cannot be var").
- Callbacks already cross (`crosses_callback`, `check_project_funcs.ms:436`), but as runtime closures, not C function pointers.
- Record layout already matches C for numeric fields: declaration order, natural alignment, size rounded up (`shape_image.ms:85`, `cl_abi.ms:362`). Only passing differs.

## Proposed solution

C-style types live in `@std/c.ms`. An extern signature uses only them, sized numbers, records of them and extern types. Manuscript `String`, `List` and `Bytes` never cross; the program converts explicitly.

```manuscript
import CChar, CInt, CLong, Ptr, c_text, text_at from "@std/c.ms"

extern type File

extern fn fopen(path, mode Ptr[CChar]) File?

extern fn fclose(move file File) CInt

extern fn getenv(name Ptr[CChar]) Ptr[CChar]?

type TimeSpec {
	seconds, nanos CLong
}

extern fn clock_gettime(clock CInt, var now TimeSpec) CInt

fn move File.close() Void! {
	if fclose(self) != 0 { return error(Error("fclose failed")) }
}

fn home() String? {
	name := c_text("HOME")
	found := getenv(name.pointer())?
	return text_at(found)
}
```

- `File` has `close`, so it is `Closeable`: scope end calls `fclose` once; a use after `fclose` is a use after move.
- `CLong` is 64-bit on Linux and macOS and 32-bit on Windows, so `TimeSpec` is right on every target without per-platform declarations.
- Manuscript never frees memory C allocated. Calls already carry the `ffi` effect (lint MSL116).

## Detailed design

### One rule for "user extern"

An `extern fn` or `extern type` declared outside the standard library (`Module.is_stdlib`, as `is_user_extern` in `check_project_funcs.ms:395` already does). The checker sets `is_user` on the HIR/MIR function and struct; both emitters read that flag instead of `described_kinds(...).is_empty()`. Stdlib externs keep the runtime convention (the C runtime is frozen).

### `@std/c.ms`

| Name | Meaning |
| --- | --- |
| `CChar`, `CShort`, `CInt`, `CLong`, `CLongLong`, `CSize`, `CSSize` and unsigned forms | aliases of sized numbers, chosen per target by the checker (LP64 or LLP64; `CChar` signedness per target) |
| `Ptr[T]` | a raw address: copies freely, never dropped, `null` allowed only as `Ptr[T]?` |
| `CText` | an owned NUL-terminated copy of a String, freed by Manuscript (it allocated it) |
| `c_text(text String) CText` | the copy; an interior NUL is an error naming its offset |
| `fn hold CText.pointer() &Ptr[CChar]` | its address, borrowed from the `CText` |
| `text_at(p Ptr[CChar]) String?` | copies a C string; `null` if not UTF-8; C memory untouched |
| `Ptr[T].read() T`, `Ptr[T].write(value T)`, `Ptr[T].at(index Int) Ptr[T]` | plain loads, stores and offsets, for `T` a number or C record |
| `fn hold Bytes.pointer() &Ptr[UInt8]`, `fn hold List[T].pointer() &Ptr[T]` | element address for C buffers; `var` forms for writing |

Only `Ptr`'s three methods and the per-target aliases need compiler support (MIR loads, stores, `getelementptr`); the rest is Manuscript code.

### Types that cross

| Manuscript | C |
| --- | --- |
| sized numbers, C aliases | same width; narrow ints sign/zero-extended per target |
| `Bool` | `_Bool`, zero-extended |
| `Ptr[T]`, `Ptr[T]?` | `T*`; `null` is `NULL` |
| `extern type T`, `T?` | opaque pointer |
| record of the above, nested | `struct` by value |
| `var` number or record | `T*`, exclusive borrow for the call |
| `fn(...) R` of the above | function pointer; top-level functions only |

Everything else (String, List, Bytes, Map, enums, closures) is rejected with a message naming the `@std/c.ms` conversion.

### Ownership, with existing modes

- Plain parameter: borrowed for the call. C must not free or keep it.
- `move` parameter: C takes it (`fclose`, `free`); the caller's name is dead.
- `var` parameter: C may write through the pointer (out-parameters).
- Extern type result: the program owns it. With `fn move T.close()` it closes at scope end; without one, scope end does nothing. User extern types get no drop glue and no clone.
- `&T` result with a `hold` argument: borrowed from that argument; never closed.
- `Ptr[T]` carries no ownership: C memory behind it is C's to free (`extern fn free(p Ptr[CChar]) Void`). A `Ptr` from `.pointer()` is a `&` borrow, so it cannot outlive its owner in Manuscript code; the checker cannot see whether C keeps it.
- Docs warn: a handle C still owns (`stdin`) must be declared `&`, or `close` will run on it.
- Callback parameter: plain means C calls it during the call only (`qsort`). Only top-level functions pass. `move` callbacks (`atexit`) are rejected: they can run after the runtime ends.

### Lowering: one classifier in MIR

- New `compiler/mir/src/c_call.ms`: `classify(module, target, sig) CSig`. `CSig` lists each argument's parts (`int`/`float`/`ptr`, bits, extension) plus `sret`, `byval` and stack copies, for SysV x86-64, AAPCS64 (Linux and Apple), and Win64.
- MIR lowering takes the target (os, arch), which it does not know today.
- No hidden conversions: `T?` of a pointer is one word with `null` as `NULL`; everything else crosses as written.
- `emit_llvm.ms` and `emit_cl` declare and call user externs from `CSig` alone; their `is_extern_direct`/`raw_pair_types` branches stay for runtime natives.

### Limits, documented (the runtime is frozen)

- C runs on the task's 512 KB stack (`MS_STACK_SLOT`, `layout.h:22`); a deep C call reports a stack overflow.
- A blocking C call stops every task on its thread; run it inside `promise(...)`.
- A promise can start on another isolate's thread (`promise_wait.c:485`), so thread-affine C state (`errno`, `strtok`, single-thread sqlite) belongs to one task.
- A callback must run on the thread that called C: compiled code finds its stack by masking the frame address.
- `longjmp`, C++ exceptions, `fork` and replacing signal handlers skip cleanup; unsupported.
- Linux links against glibc 2.28 stubs (`link/src/glibc_table.ms`): newer symbols fail to link, and the link error says so.
- Windows ucrt `char*` paths use the ANSI code page; use the `_w` functions for non-ASCII paths.
- C `stdout` and Manuscript `print` buffer separately (`io/stdout.h`).

## Components touched

| Component | Change | Test |
| --- | --- | --- |
| `compiler/hir` `check_project_funcs.ms` | table above; `is_user` flag | `hir_extern_test.ms` accept/reject |
| `compiler/mir` `c_call.ms`, `lower.ms`, `needs_drop.ms` | classifier, conversions, no drop for user extern types | `c_call_test.ms` per target |
| `compiler/emit`, `compiler/emit_cl` | user externs from `CSig` | `tests/lang/misc/extern-*.ms` on both backends |
| `src/stdlib/c.ms` | aliases, `Ptr`, `CText`, `text_at` | conformance |
| `documentation/.../native-functions.md`, wiki | table, ownership, limits | `make docs-check` |

Conformance on all six platforms: `strlen`, `fopen`/`fclose` with scope-end close, `div`, `clock_gettime`/`timespec_get` with `CLong`, `getenv` returning null, `qsort`, `toupper(-1)`-style widening. Wider struct shapes: per-target `c_call_test.ms` cases checked against the published ABI documents.

## Compatibility

- User externs no longer accept String, List, Bytes or `T!E`; callbacks become function pointers. The repo has one user extern (`bench/perf/codecs/json-failure/main.ms`, `Int` result), unaffected.
- Stdlib externs, the runtime and C files: unchanged.

## Alternatives considered

- Do nothing: number-only C functions and runtime-convention callbacks work; any C pointer in an extern type is freed by the runtime.
- New `extern "C"` form: two kinds of extern to learn; rejected by the owner.
- Per-backend classification: LLVM IR and Cranelift both leave struct classification to the frontend, so it would be written twice.
- Map `String` to `char*` implicitly: hidden copies, and bad text needs a policy at every call; explicit `c_text`/`text_at` is one rule.

## Stages

1. `is_user` rule; C aliases; no drop for user extern types; `move`/`hold`/`&`; widening; `T?` as nullable pointer. Gate: conformance on both backends.
2. `c_call.ms`; records by value; `var` pointers. Gate: per-target unit tests, `div`.
3. `@std/c.ms` (`Ptr`, `CText`, `text_at`, buffers); callbacks as function pointers. Gate: `fopen`, `getenv`, `qsort`.

## Open questions

1. Variadic C (`printf`) needs new syntax. Recommend: leave out; f-strings cover formatting.
2. `errno` must be read right after the call. Recommend: a later stage where the compiler reads it after each user extern and `@std/c.ms` exposes the last value.
3. Name `Ptr[T]` (vs `CPtr[T]`). Recommend `Ptr`: short and plain; it is only reachable through `@std/c.ms`.
