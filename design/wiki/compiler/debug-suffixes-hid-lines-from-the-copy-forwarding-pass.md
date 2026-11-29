[Wiki](../index.md) › [Compiler and build](index.md)

# Debug suffixes hid lines from the copy-forwarding pass

Verified (2026-11-23, `s += "x"` loop, `ms build --build-type Release`): `emit_copies.c` forwards `or x, 0` copies, constants, and `inttoptr(ptrtoint)` casts, but every instruction ends `, !dbg !N` in debug-info builds, which skipped line matching until stripped and restored. `emit_copies.c` also rewrites `inttoptr(ptrtoint(slot) + off)` as `getelementptr i8, ptr %slot, i64 off`.

Apply when: a pass over emitted text in `emit_func.c` matches instruction shapes. Test with debug info enabled (`ms build`), not only `--emit ir`.
Verify: `opt -passes='default<O3>'` on emitted debug-info IR folds loops over constant slots.
