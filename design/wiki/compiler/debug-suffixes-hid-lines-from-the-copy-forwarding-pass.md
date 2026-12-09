[Wiki](../index.md) › [Compiler and build](index.md)

# Debug suffixes hid lines from the copy-forwarding pass

Verified (2026-11-23, `s += "x"` loop, `ms build --build-type Release`): `emit_passes.c` forwards `or x, 0` and `getelementptr i8, ptr x, i64 0` copies and constants, but every instruction ends `, !dbg !N` in debug-info builds, which skipped line matching until stripped and restored.

Apply when: a pass over emitted text in `emit_func.c` matches instruction shapes. Test with debug info enabled (`ms build`), not only `--emit ir`.
Verify: `opt -passes='default<O3>'` on emitted debug-info IR folds loops over constant slots.
