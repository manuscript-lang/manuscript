# Variadic functions

* Status: **Proposed** (2026-12-09, checked against `e00f273e`)
* Authors: [chinmaymk](https://github.com/chinmaymk)
* Implementation: not yet implemented
* Direction: "the variadic function support was half done, can we do it properly for all language" (Chinmay, 2026-12-09)

## Summary

- Problem: only `extern fn f(..., ...)` C calls are variadic. A Manuscript `fn` cannot take a variable number of arguments, and each backend hand-codes the C rules.
- Change: Manuscript functions take a trailing variadic parameter that is a `List[T]`. C variadic ABI rules live once in `mir_c_abi`.
- Decision requested: the four choices in "Choices".

## Motivation

Today (audit of `e00f273e`):

| Area | State |
| --- | --- |
| Declare `extern fn snprintf(..., ...)` | Works. Parser: `parse_type.c`; needs a named parameter first. |
| Call it with Int, Int64, Float64, pointers | Works on LLVM and Cranelift (`tests/lang/misc/c-varargs.ms`). |
| Narrow numbers (`Int8`, `Float32`) | Rejected: "widen first". C would promote them itself. |
| Structs through `...` | Rejected with "no C type". No ABI code exists. |
| Declare a Manuscript variadic `fn` | Not supported. Docs: "Variadics and spreading are unsupported". |
| ABI rules | Split. LLVM relies on its own `...` call. Cranelift hand-codes Apple arm64 (zero-fill 8 int and 8 float slots, widen 32-bit ints) and Win64/Win arm64 (doubles in int registers, PR 8616) in `cl_call.c:call_variadic`. A third copy sits in the checker (`externs.c:body_extend_variadic`). |

Writing a logging or sum helper needs a hand-built list today:

```manuscript
total := sum_all([1, 2, 3])
```

## Proposed solution

A variadic parameter is last. Inside the function it is an ordinary `List[T]`. Callers write the values one by one.

```manuscript
fn sum(base Int, nums variadic Int) Int {
    var total = base
    for n in nums { total += n }
    return total
}

fn example() Int {
    a := sum(10)           // nums is []
    b := sum(10, 1, 2, 3)  // nums is [1, 2, 3]
    xs := [4, 5]
    c := sum(10, nums: xs) // pass an existing list by its name
    return a + b + c
}
```

C variadics keep their C spelling and get correct on every ABI:

```manuscript
extern fn snprintf(buf Ptr[CChar], size CSize, fmt ConstPtr[CChar], ...) CInt

n := snprintf(buf, 64, fmt, 7, small_int8, 2.5f32)  // promoted like C does
```

## Detailed design

- Syntax: `name variadic T` as the last parameter. Not allowed on `extern fn` (they keep `...`), on closures with inferred types, or twice. No default value.
- Typing: the parameter has type `List[T]`. Call arguments after the fixed ones must each be `T`. `nums: xs` passes a `List[T]` whole; mixing it with extra positional values is an error. Function type: `fn(Int, List[Int]) Int`; a function value is called with the list, because a function value call is positional (declarations-and-calls.md).
- Lowering: the checker rewrites the extra arguments into one list literal argument. After that it is a plain call. MIR, LLVM and Cranelift need no change for Manuscript variadics, so there is nothing to duplicate.
- Ownership: the callee borrows the list like any `List[T]` parameter. The caller owns the temporary and frees it after the call. Zero values give an empty list.
- C variadics, one rule set: `mir_c_abi.h` gains `mir_c_vararg_plan(abi, fixed, arg types)`. For each extra argument it returns a class (`INT`, `FLOAT`, `INT_AS_FLOAT_BITS`, `MEMORY`) and an extension (sign or zero to 32 or 64 bits). It owns the default promotions (narrow int to 32-bit, `Float32` to `Float64`), Apple arm64 stack placement, and Win64 / Win arm64 float-in-int-register. Cranelift reads the plan and builds its signature. LLVM keeps the native `...` call and uses the same plan only for the promotions, so the argument values match.
- Structs through `...`: out of scope. The checker keeps rejecting them, with a specific message: "pass a pointer to the struct instead".
- Diagnostics: variadic not last; variadic on extern; `nums:` mixed with positional extras; wrong element type, naming `T`.
- Docs: `declarations-and-calls.md` (replace "Variadics ... unsupported"), `grammar.md`, `generics.md` mention, wiki page under `design/wiki/compiler/`.

## Testing

- `tests/lang/functions/variadic.ms`: zero, one, many values; `nums: xs`; generic `T`; method; closure assigned to a variable.
- `tests/diagnostics/types/variadic-checks`: each diagnostic above.
- Extend `tests/lang/misc/c-varargs.ms`: `Int8`, `UInt16`, `Float32`, 9+ mixed int/float arguments to cross register-to-stack on each ABI.
- Run on LLVM and Cranelift, and dispatch `ci.yml` with `platforms: all` (Linux, macOS, Windows, x64 and arm64).
- Perf: `sum(10, 1, 2, 3)` should build the list on the stack when it does not escape; check with a callgrind comparison to `sum(10, [1, 2, 3])`.

## Choices

1. Spelling: `nums variadic Int` (word) or `nums ...Int`.
2. Passing an existing list: `nums: xs` (reuses labels, no new syntax) or a new `spread xs` keyword.
3. Narrow numbers to C `...`: auto-promote like C, or keep requiring a widened local.
4. Structs through C `...`: keep rejecting, or implement by-value per ABI.

## Alternatives considered

- Keep "pass a `List`" only: no new syntax, but every logging helper needs brackets.
- Backend-specific varargs lowering: what exists now; it already drifted (Win arm64 needed its own fix).
- Typed `...Any` varargs: needs a dynamic type; Manuscript has none.
