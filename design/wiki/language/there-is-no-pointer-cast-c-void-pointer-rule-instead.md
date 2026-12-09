[Wiki](../index.md) › [Language](index.md)

# There is no pointer cast; C's `void*` rule replaces it

Decision (Chinmay, 2026-12-07): `Ptr[T].cast[U]()` and `ConstPtr[T].cast[U]()` are removed because casts are unsafe. An `extern fn` or `CFn` call argument of type `Ptr[T]` or `ConstPtr[T]` fits a `Ptr[Void]` or `ConstPtr[Void]` parameter, and a `Ptr[Void]` converts to `Ptr[T]` anywhere, as in C. A `ConstPtr` never becomes a `Ptr`. Rule: `body_void_pointer_assignable` in `src/compiler/check/mismatch.c`; tests: `tests/diagnostics/types/c-void-pointer-rule.ms`.

Apply when: a stdlib or test change needs to reinterpret memory. Use a typed API (`CMemory[T]`, `.to_bytes()`) or a typed extern, not a new cast.

Decision (Chinmay, 2026-12-08): raw pointers are handles. `at` does not exist as a method (c.ms keeps a private `const_ptr_at` for `copy`; `CMemory` indexes natively with `mem[i]`) (an offset is `bytes_ptr(data.view(start, end))`, a checked borrow) (`body_check_ptr_access`); `read()` and `ConstPtr.copy(count)` stay, and `count` is the caller's claim.  `CMemory`, `CStr` and `CWStr` are `opaque`, so no one can forge a length. Safety comes from wrapping C in a small module; the `ffi` effect limits where raw pointers appear. Rejected: `CView`/`CViewMut` (a storable pointer with no lifetime), `c_adopt`.

Decision (Chinmay, 2026-12-09): fields in C memory use plain dot, like Go (chosen over `->`, generated methods, and a view block; "manuscript philosophy is to not do symbolic gimmicks"). `p.f` reads and `p.f = v` writes one field of the C struct a `Ptr` points at, in place, with `Ptr.read`'s `ffi` effect; `ConstPtr` fields are read-only; `m[i].f` works on a `CMemory` element. `Ptr.write(v)` exists too ("okay let’s do read and write"), for a pointer to a plain number or a whole value; this replaces the 2026-12-08 "no `Ptr.write`". Rule: [c-pointer-field-access](../../proposals/c-pointer-field-access.md); tests: `tests/lang/misc/c-pointer-fields.ms`.
