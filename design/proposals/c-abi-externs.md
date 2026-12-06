# `extern fn` speaks the C ABI

* Status: **Proposed** (2026-12-06, checked against `8f20a406`). Skeptical review: direction sound; fixed one user-extern rule, record-field limits, view dangling (views cut), test structs, existing callbacks, thread stealing; stages 3-4 cut to copied strings.
* Authors: Claude for [Chinmay](https://github.com/chinmaymk)
* Implementation: not yet implemented
* Direction: "just make existing extern work with c, including struct abi"; "the only thing we need to worry about is not freeing memory that c calls allocate"; "we have move hold etc" (Chinmay, 2026-12-05).

## Summary

- Problem: a user `extern fn` passes runtime values (`MsString*`, closure pairs), frees C handles as runtime objects, and leaves small ints unwidened, so most C functions cannot be called.
- Change: a user extern uses the platform C ABI; `move`, `var`, `hold` and `&` say who owns each pointer; one classifier in MIR serves LLVM and Cranelift. No new syntax.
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

```manuscript
extern type File

extern fn fopen(path, mode String) File?

extern fn fputs(text String, file File) Int32

extern fn fclose(move file File) Int32

fn move File.close() Void! {
	if fclose(self) != 0 { return error(Error("fclose failed")) }
}

type Div {
	quot, rem Int32
}

extern fn div(numerator, denominator Int32) Div

extern fn sqlite3_db_handle(hold statement Statement) &Database
```

- `File` has `close`, so it is `Closeable`: scope end calls `fclose` once; a use after `fclose` is a use after move.
- `div` returns a C struct by value; `sqlite3_db_handle` returns a handle borrowed from `statement`, never closed.
- Manuscript never frees memory C allocated. Calls already carry the `ffi` effect (lint MSL116).

## Detailed design

### One rule for "user extern"

An `extern fn` or `extern type` declared outside the standard library (`Module.is_stdlib`, as `is_user_extern` in `check_project_funcs.ms:395` already does). The checker sets `is_user` on the HIR/MIR function and struct; both emitters read that flag instead of `described_kinds(...).is_empty()`. Stdlib externs keep the runtime convention (the C runtime is frozen).

### Types that cross

| Manuscript | C |
| --- | --- |
| `Int8`..`Int64`, `UInt8`..`UInt64`, `Float32`, `Float` | same width; narrow ints sign/zero-extended per target |
| `Bool` | `_Bool`, zero-extended |
| unit `enum` (parameter or result only) | `int32_t` discriminant |
| `extern type T`, `T?` | opaque pointer; `null` is `NULL` |
| record of numbers, Bool, extern types, nested such records | `struct` by value |
| `var` number or record | `T*`, exclusive borrow for the call |
| `String` parameter | `const char*`, NUL-terminated copy for the call |
| `String` / `String?` result | `const char*`, copied; C memory untouched |
| `fn(...) R` of crossing types | function pointer; top-level functions only |

Rejected with the current message (listing these types): Map, Set, Bytes, List, String fields, enum or Optional fields in records, payload enums, closures with captures.

### Ownership, with existing modes

- Plain parameter: borrowed for the call. C must not free or keep it.
- `move` parameter: C takes it (`fclose`, `free`, `sqlite3_finalize`); the caller's name is dead.
- `var` parameter: C may write through the pointer (out-parameters).
- Extern type result: the program owns it. With `fn move T.close()` it closes at scope end; without one, scope end does nothing. User extern types get no drop glue and no clone.
- `&T` result with a `hold` argument: borrowed from that argument; never closed, and the owner stays alive and unchanged while it is used.
- Docs warn: a handle C still owns (`stdin`, a cached pointer) must be declared `&`, or `close` will run on it.
- Callback parameter: plain means C calls it during the call only (`qsort`). Only top-level functions pass, so nothing dangles. `move` callbacks (`atexit`) are rejected: they can run after the runtime ends.

### Text at the boundary

- A String argument with an interior NUL, or a `char*` that is not UTF-8: Open question 3.

### Lowering: one classifier in MIR

- New `compiler/mir/src/c_call.ms`: `classify(module, target, sig) CSig`. `CSig` lists each argument's parts (`int`/`float`/`ptr`, bits, extension) plus `sret`, `byval` and stack copies, for SysV x86-64, AAPCS64 (Linux and Apple), and Win64.
- MIR lowering takes the target (os, arch), which it does not know today.
- Conversions around the call are plain MIR: a NUL-terminated temporary for a String, `null` to `NULL`, `strlen` plus a copy for a `char*` result.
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
| `documentation/.../native-functions.md`, wiki | table, ownership, limits | `make docs-check` |

Conformance on all six platforms: `strlen`, `fopen`/`fputs`/`fclose` with scope-end close, `div`, `getenv` returning null, `qsort`, `toupper(-1)`-style widening. Wider struct shapes: per-target `c_call_test.ms` cases checked against the published ABI documents.

## Compatibility

- User extern String parameters and results change from runtime headers to `char*`; callbacks from runtime closures to function pointers; user `T!E` results and List/Bytes parameters are removed. The repo has one user extern (`bench/perf/codecs/json-failure/main.ms`, `Int` result), unaffected.
- Stdlib externs, the runtime and C files: unchanged.

## Alternatives considered

- Do nothing: number-only C functions and runtime-convention callbacks work; any C pointer in an extern type is freed by the runtime.
- New `extern "C"` form: two kinds of extern to learn; rejected by the owner.
- Per-backend classification: LLVM IR and Cranelift both leave struct classification to the frontend, so it would be written twice.
- `&String` views of C text (zero copy): a `hold` borrow does not stop plain calls such as `sqlite3_step` from freeing the bytes; cut.

## Stages

1. `is_user` rule; no drop for user extern types; `move`/`hold`/`&`; widening; enum as `int32`; `T?` as nullable pointer. Gate: conformance on both backends.
2. `c_call.ms`; records by value; `var` pointers. Gate: per-target unit tests, `div`.
3. Copied `char*` strings; callbacks as function pointers. Gate: `fopen`, `getenv`, `qsort`.

## Open questions

1. Variadic C (`printf`) needs new syntax. Recommend: leave out; f-strings cover formatting.
2. `errno` must be read right after the call. Recommend: a later stage where the compiler reads it after each user extern and `@std` exposes the last value.
3. Bad text. Recommend: interior NUL in an argument is a fault naming the call and offset (the program built the string); a non-UTF-8 `char*` result becomes a `String` with U+FFFD replacements, (the rule `append_lossy` in `guide_pages.ms` uses).
4. C buffers (`List[Int32]`, `Bytes` as `T*`) and owned `char*` (`strdup`). Recommend: a follow-up once stages 1-3 land.
5. Platform-dependent structs (`struct stat`, `long` fields). Recommend: out of scope; declare fixed-width fields per target.
