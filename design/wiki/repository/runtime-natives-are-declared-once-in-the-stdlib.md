[Wiki](../index.md) › [Repository](index.md)

# Runtime natives are declared once, in the stdlib

Decision (2026-12-09, runtime under 20k lines; decided by design review): a C native that only Manuscript calls has its contract in the `extern fn` of `src/stdlib/`, so it gets no C prototype. `src/runtime` builds with `-Wno-missing-prototypes` (`cmake/MsTarget.cmake`), and ms_lint's `native-entry` rule (`src/lint/natives.c`) keeps what the warning guarded: a non-static runtime function must be `msrt_*`/`msstd_*`, an `extern fn` of the stdlib, `main`, or declared in a header the file reaches through its includes.

Compiler-generated calls are a separate consumer: keep their C symbols and typed MIR signatures, but keep a stdlib `extern fn` only when source calls or declaration lookup need it. Trace explicit lowering before removing a declaration; a name reference alone does not establish which layer owns its signature. String `scalar_at`, `view_bytes`, and signed/unsigned radix formatting construct their signatures in `hir_lower_native.c`; source methods remain declared in the public stdlib.

Apply when: adding a runtime native or a C function under `src/runtime`.
Evidence: 324 prototype lines that no C code called were deleted; the glibc floor shims (`src/runtime/sys/glibc_*.c`) define C library symbols and are outside the rule.
Verify: `cmake --build --preset ci --target lint` reports `native-entry` for a helper that should be `static`.
