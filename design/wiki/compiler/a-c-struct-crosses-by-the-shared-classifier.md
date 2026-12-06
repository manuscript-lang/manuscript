[Wiki](../index.md) › [Compiler](index.md)

# A C struct crosses a call by the shared classifier

Decision (Chinmay, 2026-12-06): an `extern type` with fields is a C struct (any module); without fields it is an opaque C type used behind `Ptr`. Extern signatures mirror C exactly; safety lives in Manuscript wrapper types ([proposal](../../proposals/c-abi-externs.md)). A struct crosses by value only up to 16 bytes; a bigger one goes through `Ptr`, so no back end needs C's memory-only conventions or a Cranelift library change ("we're not building a C compiler").

Verified (2026-12-06): one classifier decides every struct crossing, `mir_c_classify` (`src/compiler/mir/mir_c_abi.c`) and its port `c_classify` (`compiler/mir/src/c_call.ms`); the four back ends only map its parts. Windows on arm64 uses AAPCS64, not Win64. Both compilers pass narrow C integers and `Bool` at their C width with `signext`/`zeroext` (`CL_EXT_S`/`CL_EXT_U`) so clang-built callees and Apple arm64's packed stack agree; C returns use `CL_EXT_NONE` and normalize `Bool` with `!= 0`. On Apple arm64, spilled scalars and HFAs pack at their natural size/alignment on the stack, whereas spilled non-HFA structs still take 8-byte `I64` slots (verified against `clang --target=arm64-apple-darwin` and macOS arm64 CI). Struct copy areas are zeroed before leaf stores so padding and tail bytes are never uninitialized. A struct C puts on the stack while a later operand still takes a register is passed after the register operands and fillers (`MirCSig`, `c_operand_order`), since backends assign slots in parameter order.

Apply when: changing extern lowering, C layout, or a back end's call path.
Evidence: `tests/checks/c-abi` (`c_abi_run`, built with the toolchain's clang), `src/compiler/mir/mir_c_abi_unit.c` (`mir_c_abi`), `compiler/mir/src/c_call_test.ms`.
Verify: `ctest --preset ci -R "mir_c_abi|c_abi_run"`; `selfhost-check` runs the same program with ms1.
