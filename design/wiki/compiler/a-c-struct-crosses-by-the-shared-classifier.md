[Wiki](../index.md) › [Compiler](index.md)

# A C struct crosses a call by the shared classifier

Decision (Chinmay, 2026-12-06): an `extern type` with fields is a C struct (any module); without fields it is an opaque C type used behind `Ptr`. Extern signatures mirror C exactly; safety lives in Manuscript wrapper types ([proposal](../../proposals/c-abi-externs.md)). A struct crosses by value only up to 16 bytes; a bigger one goes through `Ptr`, so no back end needs C's memory-only conventions or a Cranelift library change ("we're not building a C compiler").

Verified (2026-12-06): one classifier decides every struct crossing, `mir_c_classify` (`src/compiler/mir/mir_c_abi.c`) and its port `c_classify` (`compiler/mir/src/c_call.ms`); the four back ends only map its parts. Windows on arm64 uses AAPCS64, not Win64. Narrow integers beside a struct pass in a whole register already extended: a Cranelift signature that declared them `i8` zero-extended a signed `Int8`, which only a clang-built callee exposed. A struct C puts on the stack while a later operand still takes a register is passed after the register operands and fillers (`MirCSig`, `c_operand_order`), since backends assign slots in parameter order.

Apply when: changing extern lowering, C layout, or a back end's call path.
Evidence: `tests/checks/c-abi` (`c_abi_run`, built with the toolchain's clang), `compiler/mir/src/c_call_test.ms`.
Verify: `ctest --preset ci -R c_abi_run`; `selfhost-check` runs the same program with ms1.
