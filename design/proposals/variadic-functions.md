# C variadic calls: one promotion, one ABI table

* Status: **Implemented** (2026-12-09)
* Authors: [chinmaymk](https://github.com/chinmaymk)
* Implementation: this PR
* Direction: "okay let's fix and cleanup the c part, we don't need to add them to manuscript" (Chinmay, 2026-12-09). Manuscript functions do not get variadic parameters.

## Summary

- Problem: `extern fn f(a, ...)` rejected `Int8`, `Int16`, `UInt8`, `UInt16` and `Float32`, and the ABI rules for variadic placement sat inline in Cranelift's `call_variadic`.
- Change: lowering applies C's default promotions once; `mir_c_abi` owns the per-ABI placement rules.
- Decision requested: none.

## Motivation

```manuscript
extern fn snprintf(buf Ptr[CChar], size CSize, fmt ConstPtr[CChar], ...) CInt
small Int8 := -3
snprintf(buf, 64, fmt, small)  // was: "variadic argument has type Int8 ... widen first"
```

C promotes these itself. The checker made callers widen by hand, and a `Float32` branch in each backend handled a case the checker never let through.

## Detailed design

- Checker (`externs.c`): numbers `Int8` to `Int64`, `UInt8` to `UInt64`, `Float32`, `Float64`, and pointers pass. `Bool`, `String`, records and structs stay rejected, and the message names the allowed set.
- Lowering (`lower_extern.c`): each argument past the declared ones is converted with `MOP_Conv`: `Int8`, `Int16`, `UInt8`, `UInt16` to `Int32`; `Float32` to `Float64`. Both backends then only see C-promoted values, so their `Float32` special cases are deleted.
- Placement (`mir_c_abi.h`): `mir_c_vararg_kind(abi, leaf)` says how Cranelift passes one scalar: as is, widened to 64 bits (Apple arm64), or a double's bits in an integer register (Windows, x86-64 and arm64). `mir_c_vararg_stack_only(abi)` says Apple arm64 fills the 8 integer and 8 float registers first. LLVM places arguments natively and does not use either.
- Not changed: structs through `...` stay rejected; a variadic result must be a scalar.

## Testing

`tests/lang/misc/c-varargs.ms` (Debug/Cranelift and Release/LLVM): narrow integers and `Float32`, and 10 ints with 10 doubles to cross the register-to-stack limit. `tests/diagnostics/types/c-varargs-checks.ms` keeps `Bool` and `String` rejected. Run on all six platforms through `ci.yml` with `platforms: all`.

## Alternatives considered

- Manuscript variadic functions (`nums variadic Int`): dropped by the owner for now.
- Promote in each backend: what existed; it drifted (Windows arm64).
