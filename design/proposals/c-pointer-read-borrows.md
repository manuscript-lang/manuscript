# `Ptr.read()` borrows C memory; `Ptr.write()` replaces it

* Status: **Accepted** (2026-12-09). Chinmay's decisions, in his words: "remove dot access and keep only read
  write"; "read derefs the ptr and then we can refer the fields"; "write replace the contents"; "read stays a
  borrow, our general rules of one var and many non var applies here"; earlier, "no fucking boxes" and "manuscript
  philosophy is to not do symbolic gimmicks" (no `->`).
* Authors: Claude for [chinmaymk](https://github.com/chinmaymk)
* Implementation: this PR, language and the stdlib migration (`http_serve`, `http_h2`, `ws`, `compress`).

## Summary

- Problem: `Ptr[T].read()` copied the whole C struct and nothing wrote back, so the stdlib edited one field by
  copying the record out, editing it, and `memcpy`ing it back (15 `store_*` helpers). `m[i].f = v` on a
  `CMemory` crashed the compiler.
- Change: `read()` of a C struct is a borrow of the memory, like `x := a.b`; `write(v)` replaces the contents.
  A pointer has no fields of its own. The usual borrow rule (many `:=` or one `var`) keeps a borrow from outliving
  `free(p)`.

## Motivation

```
var ex = p.read()          // copied 280 bytes out
ex.status = s
store_ex(p, ex)            // memcpy(p, const_pointer_to(ex), 280)
```

- The stdlib carried 15 `store_*` helpers that exist only to write back, and three record types (`ServeExFast`,
  `ServeExTarget`, `ServeExHdrs`) that read a prefix of one allocation to copy less.
- Measured (Release, x86-64): with a borrowing `read()` the helpers and prefix types are gone,
  `serve_exchange_send`'s frame drops 1576 → 1016 B and `flush_h1_first` 1352 → 824 B. Throughput is unchanged.
- 10k idle connections stay at 157 MB: each parked task keeps one page that libuv's `uv__io_poll` (15.6 KB frame)
  dirties when the scheduler polls on its stack. That is fixed separately in the runtime.

## Detailed design

```
// ms: effect ffi
fn mark(p Ptr[ServeEx], s Int64) Void {
	var ex = p.read()          // borrows the struct at p: no copy
	ex.status = s              // one store into C memory
	ex.buf[2] = 0              // bounds-checked
	n := p.read().sent         // one load
}
```

- `r := p.read()` and `var r = p.read()` of a C struct name the memory at `p`: `r.f` is one load, `r.f = v` and
  `r = v` are stores, and a `var` argument `f(r.f)` is copied in and stored back once. Using `r` as a whole value
  (passing it to a function that takes the struct) loads it at that point.
- `p.read().f` is one load. A pointer to a number (`Ptr[Int32]`) still reads and writes a value.
- `p.write(v)` replaces the contents. `ConstPtr` has no `write`, and `var r = cp.read()` is an error: "`var`
  borrows what a ConstPtr points at to change it, but a ConstPtr is read-only".
- `p.f` on a pointer is an error ("unknown member `f` on Ptr[T]; available: read, write, …").
- `m[i].f` and `m[i].f = v` on a `CMemory` element are one load or store; this fixes the crash.

### Why this does not dangle

The borrow rule Manuscript already has applies to the pointer: many `:=` borrows or one `var` borrow, and the
owner cannot change while a borrow is in use. Handing a `Ptr` to a call or calling `p.write(v)` counts as a change,
since C may write or free the memory:

```
n := p.read()
free(p)            // error: cannot change `p` while `n` borrows it
cur = n.next
```

- A copy of the pointer (`q := p`) is a separate name the rule does not follow; the `ffi` effect marks such code.
- A field write through a `var` borrow is a use of the borrow, so `p.write(v)` followed by `r.f = 1` is caught.
- `CMemory` is owned by Manuscript, so its ordinary ownership rules prove it alive; it needs no `ffi`.
- Pointers Manuscript creates (`pointer_to`, `bytes_ptr`, …) still live for one `extern fn` call.

### Lowering

A binding of `p.read()` holds the pointer in its variable; `fn_is_c_place` treats the name, `p.read()` and
`m[i]` as C memory, and `fn_c_place_address` adds C-layout field offsets (`mir_c_layout`) and bounds-checked
array strides. Loads and stores reuse `read()`'s unaligned `c_load_val`/`c_store_val`. It is MIR, so LLVM and
Cranelift share it; a closure captures the pointer.

## Components touched

| Component | Change | Test |
| --- | --- | --- |
| `lower/lower_c.c`, `lower_stmt.c`, `lower_closure.c` | `read()` bindings name C memory; `Ptr.write` | `tests/lang/misc/c-pointer-fields.ms` |
| `own/borrows.c`, `own/live.c` | a `read()` binding borrows the pointer; handing it on changes it | `tests/diagnostics/types/c-read-borrow-ends-before-free.ms` |
| `check/bodies.c` | `var` on a `ConstPtr`'s `read()` | `tests/diagnostics/types/c-const-ptr-var-read.ms` |
| `stdlib/c.ms`, `native-functions.md` | `write`; the borrow and dangling rules | `docs-check` |

## Alternatives considered

- `read()` copies: safe snapshot, but every field edit stores the whole struct. Chinmay: "no copies".
- Plain dot through the pointer (`p.status = 200`), `p->status`, generated accessors or a view block: all built or
  sketched; Chinmay chose methods only ("remove dot access and keep only read write").
- A borrow with no free rule: simplest, but `n := p.read(); free(p); n.next` would compile; our own stdlib had it.
- `CBox[T]` or a `unique_ptr`-style owner: "no boxes"; `CMemory` already is the owner.
