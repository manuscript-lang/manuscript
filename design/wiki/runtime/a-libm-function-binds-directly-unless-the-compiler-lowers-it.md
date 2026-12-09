[Wiki](../index.md) › [Runtime](index.md)

# A libm function binds directly under its C name, unless `native_ops` lowers it to an instruction

Decided: a standard-library function that only wraps one C library call is declared in `.ms` as `extern fn sin(...) Float` under its C name and has no C wrapper (`@std/internal/libm.ms` declares `sin`, `pow`, `exp`, `fmod` and the rest of libm; `@std/math/math.ms` imports each as `libm_<name>`, because it declares Manuscript functions of the same names). An extern has no `from`: its name is its C symbol, and a clash is solved with a private module plus `import ... as`. The call lands in libm one step sooner, so it is never slower than the wrapper.

Apply when: moving a native that is one libm or libc call into `.ms`.
Rules: a native listed in `native_ops` (`src/compiler/lower/lower_intrinsics.c`) (`ceil`, `floor`, `sqrt`, `truncate` in [string.h](../../../src/runtime/core/string.h) / [internal/math.ms](../../../src/stdlib/internal/math.ms)) stays a native: lowering turns it into an instruction (`fceil`, `ffloor`, `fsqrt`, `ftrunc`), and binding it to libm by name would trade the instruction for a call. Check `native_ops` first. Pure/composite helpers (`round`, `is_integer`, `is_safe_integer`, `sign_bit`, `parse_int`, wide arithmetic) live in [math.ms](../../../src/stdlib/math/math.ms).
Evidence: [internal/math.ms](../../../src/stdlib/internal/math.ms), [string.h](../../../src/runtime/core/string.h). Callgrind on 300,000 iterations of nine math calls: 209.0M instructions before, 200.0M after, same result.
Verify: `ms test tests/lang/stdlib/math-functions.ms` on Debug and Release.
