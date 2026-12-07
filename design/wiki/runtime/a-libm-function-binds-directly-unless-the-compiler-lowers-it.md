[Wiki](../index.md) › [Runtime](index.md)

# A libm function binds directly with `from`, unless an `ms-op` lowers it to an instruction

Decided: a standard-library function that only wraps one C library call is declared in `.ms` with `extern fn name(...) T from "symbol"` and has no C wrapper (`@std/internal/math.ms` binds `sin`, `pow`, `exp`, `fmod` and the rest of libm this way). The call lands in libm one step sooner, so it is never slower than the wrapper.

Apply when: moving a native that is one libm or libc call into `.ms`.
Rules: a native whose header line carries `ms-op` (`ceil`, `floor`, `sqrt`, `truncate` in `stdmath.h`) stays a native: lowering turns it into an instruction (`fceil`, `ffloor`, `fsqrt`, `ftrunc`), and binding it to libm by name would trade the instruction for a call. Check the header for `ms-op` first. A native that adds logic (`round`, `ldexp`, `is_integer`) is not a wrapper and stays until it is rewritten in `.ms`.
Evidence: [math.ms](../../../src/stdlib/internal/math.ms), [stdmath.h](../../../src/runtime/std/stdmath.h). Callgrind on 300,000 iterations of nine math calls: 209.0M instructions before, 200.0M after, same result.
Verify: `ms test tests/lang/stdlib/math-functions.ms` on Debug and Release.
