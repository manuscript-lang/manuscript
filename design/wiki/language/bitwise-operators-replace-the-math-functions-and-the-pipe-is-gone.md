[Wiki](../index.md) › [Language](index.md)

# Bitwise operators replace the math functions, and `|` is free because the pipe is gone

Decision (Chinmay, 2026-12-08): `& | ^ ~ << >> >>>` are real operators on every integer type. They replaced `bit_and`, `bit_or`, `bit_xor`, `bit_not`, `shift_left`, `shift_right` and `shift_right_unsigned` of `@std/math`, and the natives behind them. Rotations, bit counts and `BigInt`'s `bit_*` methods stay functions.

- The pipe `x | f` had been cut from ms1 but not from the C compiler, so C removed it in the same change; `|` is bitwise OR, and a line no longer continues when the next one starts with `|`.
- Precedence (tight to loose): prefix, `* / %`, `+ -`, shifts, `&`, `^`, `|`, `..`, comparison, `not`, `and`, `or`. Bitwise binds tighter than comparison (`flags & mask == 0` works), as in Rust and Go, not C.
- Shift count is an `Int`. Negative faults; 64 or more gives 0 (or -1 for `>>` of a negative signed value). A sized type wraps what it shifts out. `>>` is arithmetic on signed types, `>>>` is logical; `shift_right_unsigned` had no other spelling, which is why `>>>` exists.
- Lowering is shared (`lower_bitwise.c` emits MIR `and or xor shl sshr ushr`), so LLVM and Cranelift agree. Fixture: `tests/lang/numbers/bitwise-operators.ms`.
- ms1 and `tools/ms1/natives` still name the old natives; ms1 was not touched.

Apply when: adding an integer operator, a precedence level, or touching the shift rules.
