[Wiki](../index.md) › [Compiler](index.md)

# An extern type with no `native_reprs` entry is a one-word runtime handle

Verified (2026-12-03): C `ms` passes an `extern type` that has no entry in `native_reprs` (`src/compiler/lower/lower_intrinsics.c`) (for example `NativeTemporary`) to the runtime as one word, the runtime object pointer. The self-hosted checker gave such a type zero words, so it lowered to an empty struct and the runtime got the address of an empty slot: `temporary("x-").get().path()` printed an empty string in Release and crashed in Debug. It looked like a drop bug but was a representation bug.

Apply when: lowering or declaring an extern type, or chasing a native call that reads a freed or empty handle.
Evidence: `tools/ms1/hir/src/check_project.ms` (`NK_EXTERN_TYPE`), `src/stdlib/internal/fs.ms`, `tests/lang/lists/var-element-argument-with-another-var`.
Verify: `ms1 run` of `root := temporary("x-").get(); print(root.path())` prints the path; the conformance `test` phase rises by about 67 fixtures.
