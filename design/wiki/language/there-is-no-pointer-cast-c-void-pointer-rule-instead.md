[Wiki](../index.md) › [Language](index.md)

# There is no pointer cast; C's `void*` rule replaces it

Decision (Chinmay, 2026-12-07): `Ptr[T].cast[U]()` and `ConstPtr[T].cast[U]()` are removed because casts are unsafe. An `extern fn` or `CFn` call argument of type `Ptr[T]` or `ConstPtr[T]` fits a `Ptr[Void]` or `ConstPtr[Void]` parameter, and a `Ptr[Void]` converts to `Ptr[T]` anywhere, as in C. A `ConstPtr` never becomes a `Ptr`. Rule: `body_void_pointer_assignable` in `src/compiler/check/mismatch.c`; tests: `tests/diagnostics/types/c-void-pointer-rule.ms`.

Apply when: a stdlib or test change needs to reinterpret memory. Use a typed API (`CMemory[T]`, `.to_bytes()`) or a typed extern, not a new cast.

Decision (Chinmay, 2026-12-08): raw pointers are handles. `at` does not exist as a method (c.ms keeps a private `const_ptr_at` for `copy`; `CMemory` indexes natively with `mem[i]`) (an offset is `bytes_ptr(data.view(start, end))`, a checked borrow) (`body_check_ptr_access`); `read()` and `ConstPtr.copy(count)` stay, and `count` is the caller's claim.  `CMemory`, `CStr` and `CWStr` are `opaque`, so no one can forge a length. Safety comes from wrapping C in a small module; the `ffi` effect limits where raw pointers appear. Rejected: `CView`/`CViewMut` (a storable pointer with no lifetime), `c_adopt`.

Decision (Chinmay, 2026-12-09): a pointer has no fields ("remove dot access and keep only read write"; no `->`: "manuscript philosophy is to not do symbolic gimmicks"). `p.read()` of a C struct borrows the memory, never copies ("read derefs the ptr and then we can refer the fields"; "no copies"): `var r = p.read(); r.f = v` is one store. `p.write(v)` replaces the contents. "read stays a borrow, our general rules of one var and many non var applies here": handing `p` to a call or `p.write` while a borrow is used is an error; `var` on a `ConstPtr`'s read is an error. `m[i].f = v` works on a `CMemory` element. Rule: [c-pointer-read-borrows](../../proposals/c-pointer-read-borrows.md); tests: `tests/lang/misc/c-pointer-fields.ms`, `tests/diagnostics/types/c-read-borrow-ends-before-free.ms`.
