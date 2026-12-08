[Wiki](../index.md) › [Language](index.md)

# There is no pointer cast; C's `void*` rule replaces it

Decision (Chinmay, 2026-12-07): `Ptr[T].cast[U]()` and `ConstPtr[T].cast[U]()` are removed because casts are unsafe. An `extern fn` or `CFn` call argument of type `Ptr[T]` or `ConstPtr[T]` fits a `Ptr[Void]` or `ConstPtr[Void]` parameter, and a `Ptr[Void]` converts to `Ptr[T]` anywhere, as in C. A `ConstPtr` never becomes a `Ptr`. Rule: `body_void_pointer_assignable` in `src/compiler/check/conversions.c`; tests: `tests/diagnostics/types/c-void-pointer-rule.ms`.

Apply when: a stdlib or test change needs to reinterpret memory. Use a typed API (`CMemory[T]`, `.to_bytes()`) or a typed extern, not a new cast.

Decision (Chinmay, 2026-12-08): raw pointers are handles. `Ptr.write` and `at` do not exist as methods (c.ms keeps a private `const_ptr_at` for `copy`; `CMemory` indexes natively with `mem[i]`) (an offset is `bytes_ptr(data.view(start, end))`, a checked borrow) (`body_check_ptr_access`); `read()` and `ConstPtr.copy(count)` stay, and `count` is the caller's claim. Writes go through `CMemory` or a C function. `CMemory`, `CStr` and `CWStr` are `opaque`, so no one can forge a length. Safety comes from wrapping C in a small module; the `ffi` effect limits where raw pointers appear. Rejected: `CView`/`CViewMut` (a storable pointer with no lifetime), `c_adopt`.
