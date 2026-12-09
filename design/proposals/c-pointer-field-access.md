# Field access through C pointers

* Status: **Accepted** (2026-12-09): Chinmay chose plain dot, like Go, over `->`, generated methods, or a view block. He then approved `Ptr.write` for a pointer to a plain number or a whole value ("okay let’s do read and write"). Skeptical review: three bugs found and fixed (a `ConstPtr` write through a `var` argument or `fn var` receiver; a crash when a closure writes through a captured pointer; the language server lost `p.f` references); the dangling claim was narrowed to item 4 below.
* Authors: Claude for [chinmaymk](https://github.com/chinmaymk)
* Implementation: this PR, language and the stdlib migration (`http_serve`, `http_h2`, `ws`, `compress`).
* Direction: Chinmay, 2026-12-08: "I should be able to read a ptr" with zero copy; "the big question is how do we
  ensure pointers dont dangle"; "no boxes" (no `CBox`, no new pointer type names).

## Summary

- Problem: `Ptr[T].read()` copies the whole C struct and nothing writes back, so editing one field copies the record
  out, edits it, and `memcpy`s it back. `m[i].f = v` on a `CMemory` crashes the compiler.
- Change: `p.field` and `p.field = v` through `Ptr[T]`, `ConstPtr[T]` (read only) and `CMemory` elements are one
  load or one store in place; `Ptr[T].write(v)` stores a whole value. No new type, keyword or syntax.
- Decision: approved direction; this file records the dangling rule.

## Motivation

The HTTP server keeps a 280-byte exchange record in C memory and edits it the only way the language allows:

```
var ex = p.read()          // copies 280 bytes out
ex.status = s
store_ex(p, ex)            // memcpy(p, const_pointer_to(ex), 280): two more copies
```

- Measured (`ms build`, Release, x86-64, this commit): that function has a 304-byte frame and calls `memcpy`; the
  same edit written `p.status = s; p.a += 1` is `movq $4, 0x110(%r14)` and a load, add and store, no frame.
- The stdlib carries 172 `read()` calls, 15 `store_*` helpers that exist only to write back, and three record types
  (`ServeExFast`, `ServeExTarget`, `ServeExHdrs`) that read a prefix of one allocation to copy less. Each is a
  workaround for the missing operation.
- Migrated (2026-12-09, Release, x86-64): the 14 helpers and three prefix types are gone; `serve_exchange_send`'s
  frame drops 1576 → 1016 B and `flush_h1_first` 1352 → 824 B. 10k idle connections stay at 157 MB (Go: 198 MB
  on the same machine): every parked task's stack keeps one page dirtied by libuv's `uv__io_poll` (15.6 KB frame),
  which runs on whichever task parks. That is a runtime issue, not a pointer one.
- `m[1].inner.y = 7` on a `CMemory` fails with "internal compiler error: only a list or a map can be probed".

## Detailed design

### The rule

A *C place* is a field or fixed-array element in C memory:

- `p.f`, where `p` is a `Ptr[T]` or `ConstPtr[T]` and `T` is a C struct with field `f`;
- `m[i].f`, where `m` is a `CMemory[T]`;
- `e.f` or `e[i]` below a C place, for a nested C struct or fixed C array.

Reading a C place is one load of the field's C value; assigning one is one store. Nothing else is copied, and no
borrow of C memory is ever made: the value read is a copy of that one field, and a write ends at the statement.

```
// ms: effect ffi
fn mark(p Ptr[ServeEx], s Int64) Void {
	p.status = s               // one store
	p.sent += 1                // one load, one store
	p.buf[2] = 0               // bounds-checked against the array's length
}
```

- `ConstPtr` reads only, by assignment, `var` argument or `fn var` receiver alike: "cannot assign through a
  ConstPtr, which is read-only; take a Ptr[T] to write C memory".
- Writing through a pointer needs no `var` on the pointer: the pointer is unchanged. `Ptr` against `ConstPtr` is
  the mutability. A `CMemory` element still needs `var m`, since `m` owns the memory.
- A nullable `Ptr[T]?` has no fields; test it with `!= null` first (narrowing applies).
- `p.f` and `p.f = v` through a pointer carry `Ptr.read`'s `ffi` effect (lint MSL116 names `Ptr.read`). A
  `CMemory` element does not: it is owned and bounds-checked.
- `Ptr[T].write(value T)` stores a whole C value or struct, the counterpart of `read()`. It is the only way to store
  through a `Ptr[Int32]`. `read()` stays for a deliberate copy.
- There is no method call through a pointer (`p.method()`): call it on `p.read()`.

### Why this does not dangle

Every piece of C memory has an owner, and the owner decides the rule:

1. **Manuscript owns it** (`CMemory[T]`): `m[i].f` needs `m` alive, which the existing ownership rules prove. No
   `ffi`, no new rule.
2. **C owns it** (`Ptr[T]` from an `extern fn`): only C knows when it frees. The checker cannot see that, so every
   access carries `ffi`, the same contract as `read()` today. A wrapper module keeps these lines in one place.
3. **Manuscript code never keeps a pointer it made.** The pointers it creates (`pointer_to`,
   `const_pointer_to`, `bytes_ptr`, `list_ptr`, `.pointer()`) are valid only as an `extern fn` argument, and a field
   access hands out a copied value, never a view into C memory.
4. **What C hands back is C's word.** An extern may return the pointer it was given (`memset`), or an address made
   from an `Int` (`ms_serve_int_to_ptr` in the HTTP server). Either can outlive Manuscript-owned memory; both are
   inside `ffi`, as with `read()` today. The migration PR removes the server's `Int` round trip.

### Lowering

One function, `fn_c_place_address` (`src/compiler/lower/lower_c.c`), turns a C place into pointer arithmetic: the
pointer (or `CMemory` element address after its bounds check), plus each field's C-layout offset (`mir_c_layout`),
plus a bounds-checked stride for array elements. Reads and writes reuse the unaligned `c_load_val`/`c_store_val`
that `read()` uses. It is MIR, so LLVM and Cranelift share it.

## Components touched

| Component | Change | Test |
| --- | --- | --- |
| `check/exprs.c` | a field of `Ptr[T]`/`ConstPtr[T]` to a C struct | `tests/lang/misc/c-pointer-fields.ms` |
| `check/effects.c` | the field access carries `Ptr.read`'s effects | lint MSL116 in the same test file |
| `own/look_stores.c`, `check/externs.c` | writes through `ConstPtr` rejected; through `Ptr` need no `var` | `tests/diagnostics/types/c-const-ptr-write.ms` |
| `lower/lower_c.c` | C places; `Ptr.write` | the test above under LLVM and Cranelift |
| `stdlib/c.ms`, `native-functions.md` | `Ptr.write`; the rule and the dangling contract | `docs-check` |

## Alternatives considered

- Do nothing: keep `read()` + `memcpy`. Costs the frames measured above and keeps the 14 helpers.
- Only `Ptr.write`: fixes write-back but every edit still copies the record twice.
- `p->f`, generated `p.f()`/`p.set_f(v)`, or a `view p as r { }` block to mark C memory: Chinmay chose plain dot
  ("manuscript philosophy is to not do symbolic gimmicks"); the `Ptr` type and the `ffi` effect already mark it.
- `CBox[T]` or a `unique_ptr`-style owner: rejected by Chinmay ("no boxes"); `CMemory` already is the owner.
- A borrow (`&p.f`) of C memory: it could outlive C's `free` and the checker could not see it. Not offered.
