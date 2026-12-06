# `extern fn` speaks the C ABI

* Status: **Approved** (Chinmay, 2026-12-06: "cut the fluff, and build it"), checked against `15327057`. Three skeptical review rounds applied (nullability, field places, buffers C keeps, callbacks, per-target code).
* Authors: Claude for [Chinmay](https://github.com/chinmaymk)
* Implementation: in progress, staged below.
* Direction (Chinmay, 2026-12-05/06): reuse `extern`, no `extern "C"`; extern signatures mirror C exactly and safety lives in Manuscript wrappers; never free C memory; pointers explicit, no casts; `pointer_to` kept; runtime calls move onto this ABI.

## Summary

- Problem: a user `extern fn` passes runtime values, frees C handles as runtime objects and cannot express structs, pointers, varargs, callbacks or errno.
- Change: externs use the platform C ABI with C types from `@std/c.mn`; one MIR classifier serves both backends.
- Decision: approved; open questions answered with the recommendations below.

## Rules

1. Signatures mirror C: one parameter per C parameter, C field names and order. A C pointer is `Ptr[...]`.
2. `move`, `hold`, `var` are errors on extern parameters; wrapper types carry them.
3. `extern type X` is an opaque C type, used only behind `Ptr`. `extern type X { fields }` is a C struct (C layout, by value, every field zero by default so `X()` is `{0}`); `extern union X { members }` is a C union. Plain types never cross.
4. Null follows C's contract: parameters, callback parameters and function-pointer fields are `Ptr[T]` or `Ptr[T]?` as C documents. Extern results, data fields, out-parameter pointees and arrays C fills are `Ptr[T]?`. Same for `CFn`.
5. Reads and writes through a pointer are explicit and trust C: `p.get()`, `p.set(v)`, field places `p.f` (C's `p->f`; a field shadows a `Ptr` method), `p.list(n)`.
6. `pointer_to(place)` and `.pointer()` may only be call arguments. Memory C keeps after the call is owned by `CMemory[T]`.
7. Manuscript never frees memory C allocated; a wrapper's `fn move close` calls the C free function.
8. One classifier (`mir_c_classify`, `compiler/mir/src/c_call.mn`) decides every crossing, in calls and in callbacks.

## Types that cross

| Manuscript | C |
| --- | --- |
| sized ints and floats, `Int`, `Float` | same width; narrow ints widened per target |
| `CInt`, `CUInt`, `CShort`, `CUShort`, `CLongLong`, `CULongLong`, `CSize`, `CSSize`, `CIntPtr` | aliases of their sized int on every supported target |
| `CLong`, `CULong`, `CChar` | distinct ints (Windows `long` is 32-bit; arm64 Linux `char` is unsigned) |
| `Bool` | `_Bool` |
| `Ptr[T]`, `Ptr[T]?`, `CFn[F]`, `CFn[F]?` | pointer, one word, null is 0 |
| `extern type`/`extern union` with fields | struct/union by value |
| `Array[T, N]` (field or local) | `T x[N]`; `Array[T, 0]` last field is a flexible member, only behind `Ptr` |
| `CErrno[T]`, `CLastError[T]` (results) | `T`, plus `errno`/`GetLastError()` read right after the call |

Anything else is rejected naming the fix. Literals and C aliases take the expected type.

## `@std/c.mn`

- `export opaque extern type Ptr[T] { address UInt64 }`; `equals`, `address`, `to_string` are Manuscript. `get`, `set`, field places and `list` are compiler ops. `read`, `write`, `at`, `is_null`, `null_ptr` are removed.
- `CList[T]`: (pointer, length) value; `[i]` bounds-checked copy, `set`, `length()`, `for`, `pointer()`.
- `pointer_to(place)`: address of a C-typed local, field or field place. `.pointer()` on `var List[T]` (writable), `Bytes`, `CStr` (read-only), `Array` places; never null.
- `CStr.from(text) CStr!` (inner NUL names its offset); `Ptr[CChar].decode_utf8() String?` and `.to_bytes()` read to the NUL; same on `CList[CChar]` and `Array[CChar, N]`; `CWStr`, `Ptr[UInt16].decode_utf16()`.
- `CMemory[T]`: `new(count)?`, `pointer()`, `list()`, `fn move close` (calloc/free).
- `c_size[T]()`, `c_align[T]()`; `c_fn(f) CFn[F]`; a `CFn` is called like a function.
- A generic extern is allowed when its type parameters appear only under `Ptr` and are C types (`free[T]`, `bind[A]`).

## Example

```manuscript
extern type Sqlite3

extern fn sqlite3_open(path Ptr[CChar], db Ptr[Ptr[Sqlite3]?]) CInt
extern fn sqlite3_close(db Ptr[Sqlite3]?) CInt

type Database {
	raw Ptr[Sqlite3]
}

fn open_database(path String) Database! {
	c_path := CStr.from(path)?
	var db Ptr[Sqlite3]? = null
	status := sqlite3_open(c_path.pointer(), pointer_to(db))
	if status == 0 and db != null { return ok(Database(db)) }
	void sqlite3_close(db)
	return error(Error(f"sqlite3_open failed: {status}"))
}

fn move Database.close() Void {
	void sqlite3_close(self.raw)
}
```

## Varargs, callbacks, errno

- `extern fn printf(format Ptr[CChar], ...) CInt`: each variadic argument crosses with its static type; only promoted types (`CInt`, `CUInt`, `CLong`, `CULong`, `Int64`, `UInt64`, `Float64`, `Ptr`); a bare literal is an error.
- `c_fn(f)` accepts any top-level function. The callback entry checks it runs on the thread that made the call into C and aborts (134) otherwise; a function that is thread-free (C types, `Ptr`, externs only) skips the check and may run on any thread. `pointer_to` of any Manuscript value may be user data for a callback made during that call.
- `CErrno[T]` reads `errno` in the instruction after the call; nothing else reads it.

## Per-target code

- `os()` and `arch()` are constants. An `if` over constants is a constant; a type alias may be such an `if`. Every branch is checked; only the target's is compiled; an extern called only in another target's branch is never declared.
- A picked alias exposes only fields every branch has with the same type.
- `extern fn stat(...) CInt from "stat$INODE64"` gives a link name that is not a Manuscript name. `extern packed type` is a packed struct.
- `@std/c/posix.mn` and `@std/c/win32.mn` ship checked layouts, flags and symbols.

## Language changes outside C

- Narrow a `var` optional when nothing writes or borrows it between the test and the use (the example above needs it).
- `[link]` in `mn.toml`: `libraries`, `frameworks`, `paths`, per OS.

## Lowering

- `mir_c_layout` gives C size, alignment and offsets; values are copied into C layout in a frame slot at the call.
- A struct crosses by value only up to 16 bytes; a bigger one goes through `Ptr` (Chinmay, 2026-12-06: "we're not building a C compiler"). So neither backend needs C's memory-only conventions (`byval`, arm64's x8 result pointer).
- `mir_c_classify` (`c_classify` in ms1) implements SysV x86-64, AAPCS64 (Apple's packed stack too; varargs in stage 4) and Win64: register parts, the address of a copy, or (Win64) a hidden result pointer as the first parameter. A struct that no longer fits the registers left goes to the stack as eightbytes: backends pass register operands first, one filler per free register, then stack operands in order.

## Components touched

| Component | Change | Test |
| --- | --- | --- |
| `src/compiler/check`, `compiler/hir` | C function and struct rules, nullability, generics, varargs, `var` narrowing | `tests/diagnostics/types/c-*` |
| `src/compiler/mir`, `compiler/mir` | layout, classifier, pointer ops, `CErrno`, callback entry | `tests/checks/c-abi` against a C file |
| emitters (both compilers, both backends) | C calls and callbacks from the classifier | `c_abi_run` Debug and Release |
| `src/stdlib/c.mn`, `c/posix.mn`, `c/win32.mn` | the API above | conformance, all six platforms |

## Alternatives considered

- Do nothing: only number-only C functions work, and a C pointer in an extern type is freed by the runtime.
- Implicit `String`→`char*` and `var` out-params: hidden copies and a second spelling of a C pointer; rejected for explicit `pointer_to`.
- Structs over 16 bytes by value: needs new Cranelift library functions (arm64's x8 result pointer, `byval` copies) for an uncommon C style; big C structs travel by pointer.

## Stages

1. C structs by value in both compilers. Gate: `c_abi_run`, diagnostics fixtures.
2. `Ptr` as an opaque struct, `Ptr[T]?`, `get`/`set`/field places, `CList`, `pointer_to`, `var` narrowing.
3. C int aliases, `CStr`, strings, `CMemory`, generic `Ptr` externs, `Array[T, N]`.
4. Varargs, `CFn` calls and `c_fn`, `CErrno`, `extern union`, `extern packed type`, link names, `[link]`.
5. `os()`/`arch()` constants and picked aliases; `@std/c/posix.mn`, `@std/c/win32.mn`.
6. Runtime natives move onto C-ABI externs one stdlib module at a time; `compiler/natives/` is deleted. Gate: `bench/perf` within noise.
