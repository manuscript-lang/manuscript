[Wiki](../index.md) › [Compiler](index.md)

# C variadic arguments are promoted once in lowering, placed per ABI in mir_c_abi

Decision (2026-12-09, Chinmay): fix and clean up the C `...` path only; Manuscript functions do not get variadic parameters. Verified: `lower_extern.c` applies C's default promotions (narrow ints to Int32, Float32 to Float64) to every argument past the declared ones, so LLVM's `...` call and Cranelift see the same values. Cranelift places arguments itself through the same classifier as C structs: `mir_c_sig_placed` marks a variadic call's extras (all on the stack on Apple arm64, floats in integer registers on Windows) and `clx_c_call` emits them with `mir_c_vararg_kind`; there is no separate variadic call routine. Do not copy those rules into a backend. LLVM places arguments natively. Structs through `...` stay rejected.

Apply when: changing C variadic calls, `body_extend_variadic`, `call_variadic` in `cl_call.c`, or a new platform ABI.
Evidence: `tests/lang/misc/c-varargs.ms`, `tests/diagnostics/types/c-varargs-checks.ms`, PR 8616 (Windows arm64 floats).
