// ms: allow_effect ffi
// ms: allow_effect std.random.read

import (
	Bytes from "@std/bytes.ms",
	CInt, pointer_to from "@std/c.ms",
	panic from "@std/core.ms",
	wrapping_multiply from "@std/math/bits.ms",

	msrt_float_to_bits,
	msstd_bigint_equal,
	msstd_math_ceil,
	msstd_math_floor,
	msstd_math_sqrt,
	msstd_math_truncate from "@std/internal/abi/runtime.ms",
	msstd_big_bits,
	msstd_bigint_abs,
	msstd_bigint_add,
	msstd_bigint_bit_and,
	msstd_bigint_bit_not,
	msstd_bigint_bit_or,
	msstd_bigint_bit_xor,
	msstd_bigint_compare,
	msstd_bigint_divide,
	msstd_bigint_from_int,
	msstd_bigint_gcd,
	msstd_bigint_inverse_mod,
	msstd_bigint_lcm,
	msstd_bigint_modulo,
	msstd_bigint_multiply,
	msstd_bigint_negate,
	msstd_bigint_pow,
	msstd_bigint_pow_mod,
	msstd_bigint_quotient,
	msstd_bigint_remainder,
	msstd_bigint_shift_left,
	msstd_bigint_shift_right,
	msstd_bigint_sign,
	msstd_bigint_sqrt,
	msstd_bigint_subtract,
	msstd_bigint_to_float,
	msstd_bigint_to_int from "@std/internal/bigint/bigint.ms",
	bigint_mod_sqrt, bigint_probable_prime from "@std/internal/bigint/prime.ms",
	msstd_bigint_parse,
	msstd_bigint_to_string_radix from "@std/internal/bigint/text.ms",
	acos as libm_acos,
	acosh as libm_acosh,
	asin as libm_asin,
	asinh as libm_asinh,
	atan as libm_atan,
	atan2 as libm_atan2,
	atanh as libm_atanh,
	cbrt as libm_cbrt,
	copysign as libm_copysign,
	cos as libm_cos,
	cosh as libm_cosh,
	exp as libm_exp,
	exp2 as libm_exp2,
	expm1 as libm_expm1,
	fma as libm_fma,
	fmod as libm_fmod,
	frexp as libm_frexp,
	hypot as libm_hypot,
	ldexp as libm_ldexp,
	log as libm_log,
	log10 as libm_log10,
	log1p as libm_log1p,
	log2 as libm_log2,
	modf as libm_modf,
	nextafter as libm_nextafter,
	pow as libm_pow,
	remainder as libm_remainder,
	rint as libm_rint,
	sin as libm_sin,
	sinh as libm_sinh,
	tan as libm_tan,
	tanh as libm_tanh from "@std/internal/c/libm.ms",
	invalid_data, invalid_input, out_of_range from "@std/internal/runtime/errors.ms",
	clamped, greater, lesser from "@std/internal/runtime/order.ms",
	radix_digit from "@std/internal/text/ascii.ms",
)

/*
Floating-point and integer math: trigonometric, exponential, logarithmic and rounding functions on `Float`;
constants such as `pi` and `max_int`; `Int` helpers for bit manipulation, wrapping arithmetic and 128-bit word arithmetic;
text parsing with `parse_int` (floats parse with `text.parse_float()`); and `BigInt`, an arbitrary-precision integer, with `factorial` and `binomial`.
Float functions follow IEEE 754 rules for NaN, infinities and signed zero. For exact fractions see `@std/math/big.ms`,
for complex numbers `@std/math/complex.ms`, and for summary statistics `@std/math/statistics.ms`.
*/

// Returns the inverse cosine in radians.
export fn acos(value Float) Float {
	return libm_acos(value)
}

// Returns the inverse sine in radians.
export fn asin(value Float) Float {
	return libm_asin(value)
}

// Returns the inverse tangent in radians.
export fn atan(value Float) Float {
	return libm_atan(value)
}

// Returns the angle in radians from the positive x axis to the point `(x, y)`, in -pi
// through pi. The signs of both arguments pick the quadrant, which is why `y` comes
// first.
export fn atan2(y, x Float) Float {
	return libm_atan2(y, x)
}

// Rounds upward to the nearest whole number.
export fn ceil(value Float) Float {
	return msstd_math_ceil(value)
}

// Returns the cosine of an angle in radians.
export fn cos(value Float) Float {
	return libm_cos(value)
}

// Returns the hyperbolic cosine.
export fn cosh(value Float) Float {
	return libm_cosh(value)
}

// Euler's number, the base of natural logarithms.
export e Float := 2.718281828459045

// Returns e raised to `value`.
export fn exp(value Float) Float {
	return libm_exp(value)
}

// Returns 2 raised to `value`; infinities and NaN follow IEEE floating-point rules.
export fn exp2(value Float) Float {
	return libm_exp2(value)
}

// Rounds to the nearest integer, choosing the even integer at a tie; preserves signed
// zero, infinities, and NaN.
export fn round_to_even(value Float) Float {
	return libm_rint(value)
}

// Returns `value`'s magnitude with `sign`'s sign bit, including signed zero and NaN.
export fn copy_sign(value, sign Float) Float {
	return libm_copysign(value, sign)
}

// Reports the sign bit, including for negative zero and negative NaN.
export fn sign_bit(value Float) Bool {
	return msrt_float_to_bits(value) < 0
}

// Returns the next representable Float from `value` toward `toward`, crossing
// subnormals, zero, and infinity exactly. Equal operands return `toward`, including its
// zero sign; either NaN operand gives NaN.
export fn next_after(value, toward Float) Float {
	return libm_nextafter(value, toward)
}

// Computes `left * right + addend` with one rounding, avoiding the intermediate
// product's rounding and overflow.
export fn fma(left, right, addend Float) Float {
	return libm_fma(left, right, addend)
}

// A binary decomposition from `frexp`; `frexp(8.0)` has fraction 0.5 and exponent 4.
export type BinaryFloatParts {
	// The signed fraction; its magnitude is at least 0.5 and less than 1 for finite
	// nonzero inputs.
	fraction Float
	// The power of two; zero for zero, infinity, or NaN inputs.
	exponent Int
}

// The integer and fractional parts from `modf`; `modf(-2.75)` has integer -2.0 and
// fraction -0.75.
export type FloatParts {
	// The input truncated toward zero, retaining its sign, including zero and infinity.
	integer Float
	// The remainder after truncation, retaining the input's sign, including zero;
	// signed zero for infinity.
	fraction Float
}

// Decomposes `value` exactly as fraction * 2^exponent; use `ldexp` to reconstruct it.
// Zero, infinity and NaN give the unchanged fraction and exponent 0.
export fn frexp(value Float) BinaryFloatParts {
	if value == 0.0 or not value.is_finite() {
		return BinaryFloatParts(fraction: value, exponent: 0)
	}

	var exponent CInt = 0
	fraction := libm_frexp(value, pointer_to(exponent))
	return BinaryFloatParts(fraction: fraction, exponent: exponent.to_int())
}

// Multiplies `fraction` by 2^exponent with normal IEEE rounding, overflow and subnormal
// underflow. Accepts every Int exponent and preserves signed zero, infinity and NaN.
export fn ldexp(fraction Float, exponent Int) Float {
	var clamped = exponent

	if clamped > 4096 { clamped = 4096 } else if clamped < -4096 { clamped = -4096 }

	return libm_ldexp(fraction, clamped.to_int32() or 0)
}

// Splits `value` into an integer truncated toward zero and its fractional remainder,
// both with the input's sign. Infinity gives itself and signed zero; NaN gives NaN for
// both parts.
export fn modf(value Float) FloatParts {
	var integer = 0.0
	fraction := libm_modf(value, pointer_to(integer))
	return FloatParts(integer: integer, fraction: fraction)
}

/*
Returns `left - n * right`, where n is the nearest integer to left/right, choosing an even n at a tie.
The result's magnitude is at most abs(right)/2; a zero result keeps left's sign.
A zero right, infinite left, or NaN input gives NaN; an infinite right returns finite left unchanged.
*/
export fn ieee_remainder(left, right Float) Float {
	return libm_remainder(left, right)
}

// Rounds downward to the nearest whole number.
export fn floor(value Float) Float {
	return msstd_math_floor(value)
}

// Returns the length of the hypotenuse for sides `left` and `right`.
export fn hypot(left, right Float) Float {
	return libm_hypot(left, right)
}

// Returns the natural logarithm.
export fn log(value Float) Float {
	return libm_log(value)
}

// Returns the base-10 logarithm.
export fn log10(value Float) Float {
	return libm_log10(value)
}

// Returns the base-2 logarithm.
export fn log2(value Float) Float {
	return libm_log2(value)
}

// Returns the greater of two values, or `left` when they compare equal. Float orders
// NaN above every other value, so a NaN operand makes the result NaN.
export fn max[T Comparable](hold left, right &T) &T {
	return greater(left, right)
}

// Returns the lesser of two values, or `left` when they compare equal. Float orders NaN
// above every other value, so `min` ignores a NaN operand unless both are NaN.
export fn min[T Comparable](hold left, right &T) &T {
	return lesser(left, right)
}

// Pi, the ratio of a circle's circumference to its diameter.
export pi Float := 3.141592653589793

// Returns `base` raised to `exponent`.
export fn pow(base, exponent Float) Float {
	return libm_pow(base, exponent)
}

// Returns `base` raised to a nonnegative integer `exponent`, or null when the exponent
// is negative or the result does not fit in Int. Example: `pow_int(2, 10)` is 1024.
//
// <!-- manuscript-example: {"mode":"fragment","given":[]} -->
// ```manuscript
// import pow_int from "@std/math/math.ms"
//
// value := pow_int(2, 10)
// if value != null {
//     print(value)  // 1024
// }
// ```
export fn pow_int(base, exponent Int) Int? {
	if exponent < 0 { return null }

	var result = 1
	var factor = base
	var left = exponent

	while left > 0 {
		if left % 2 == 1 {
			next_result := checked_multiply(result, factor)
			if next_result == null { return null }

			result = next_result
		}

		left /= 2

		if left > 0 {
			next_factor := checked_multiply(factor, factor)
			if next_factor == null { return null }

			factor = next_factor
		}
	}

	return result
}

// Multiplies two Ints, or returns null when the product does not fit in Int.
fn checked_multiply(left, right Int) Int? {
	if left == 0 or right == 0 { return 0 }

	product := wrapping_multiply(left, right)
	if left == min_int and right == -1 { return null }
	if right == min_int and left == -1 { return null }
	if product / right != left { return null }

	return product
}

// The floor quotient and the remainder of `divmod`.
export type DivMod {
	// The quotient rounded toward negative infinity.
	quotient Int
	// The remainder, which is zero or has the sign of the divisor.
	remainder Int
}

// Divides rounding toward negative infinity, like Python's `divmod`: the remainder
// has the divisor's sign and `quotient * divisor + remainder` is the dividend. Returns
// null for a zero divisor or the one overflowing case, `min_int` by -1.
// Example: `divmod(-7, 2)` is quotient -4, remainder 1.
//
// <!-- manuscript-example: {"mode":"fragment","given":[]} -->
// ```manuscript
// import divmod from "@std/math/math.ms"
//
// parts := divmod(7, 2)
// if parts != null {
//     print(f"{parts.quotient} remainder {parts.remainder}")  // 3 remainder 1
// }
// ```
export fn divmod(dividend, divisor Int) DivMod? {
	if divisor == 0 { return null }

	if divisor == -1 {
		if dividend == min_int { return null }
		return DivMod(quotient: -dividend, remainder: 0)
	}

	var quotient = dividend / divisor
	var remainder = dividend % divisor

	if remainder != 0 and (remainder < 0) != (divisor < 0) {
		quotient -= 1
		remainder += divisor
	}

	return DivMod(quotient: quotient, remainder: remainder)
}

// Returns the non-negative greatest common divisor; `gcd(0, 0)` is zero. Faults like
// `abs` when the result is 2^63, which Int cannot hold.
//
// <!-- manuscript-example: {"mode":"fragment","given":[]} -->
// ```manuscript
// import gcd, parse_int, sqrt from "@std/math/math.ms"
//
// print(sqrt(16.0))         // 4
// print(gcd(12, 18))        // 6
// print(parse_int("ff", 16)?)  // 255
// ```
export fn gcd(left, right Int) Int {
	var a = left.abs()
	var b = right.abs()

	while b != 0 {
		next := a % b
		a = b
		b = next
	}

	return a
}

// Returns the non-negative least common multiple; zero when either value is zero.
// Faults like any Int overflow when the result does not fit.
export fn lcm(left, right Int) Int {
	if left == 0 or right == 0 { return 0 }
	return (left / gcd(left, right) * right).abs()
}

// Returns the floor of the square root, or null for a negative value.
// Example: `isqrt(17)` is 4.
export fn isqrt(value Int) Int? {
	if value < 0 { return null }
	if value < 2 { return value }

	var low = 1
	var high = value / 2 + 1
	if high > 3037000499 { high = 3037000499 }

	while low < high {
		mid := low + (high - low + 1) / 2

		if mid <= value / mid {
			low = mid
		} else {
			high = mid - 1
		}
	}

	return low
}

// Returns the floating-point remainder of `left / right` with the sign of `left`, like
// Int `%` (C `fmod`), not the IEEE round-to-nearest remainder: `remainder(5.0, 3.0)` is
// 2.0. A zero `right` or infinite `left` gives NaN; an infinite `right` returns `left`.
export fn remainder(left, right Float) Float {
	return libm_fmod(left, right)
}

// Rounds to the nearest whole number, with ties toward positive infinity.
export fn round(value Float) Float {
	if not value.is_finite() or value == 0.0 { return value }

	var rounded = msstd_math_floor(value)
	if value - rounded >= 0.5 { rounded += 1.0 }
	return if rounded == 0.0 { libm_copysign(0.0, value) } else { rounded }
}

// Returns the sine of an angle in radians.
export fn sin(value Float) Float {
	return libm_sin(value)
}

// Returns the hyperbolic sine.
export fn sinh(value Float) Float {
	return libm_sinh(value)
}

// Returns the non-negative square root.
export fn sqrt(value Float) Float {
	return msstd_math_sqrt(value)
}

// Returns the tangent of an angle in radians.
export fn tan(value Float) Float {
	return libm_tan(value)
}

// Returns the hyperbolic tangent.
export fn tanh(value Float) Float {
	return libm_tanh(value)
}

// Truncates a value toward zero.
export fn truncate(value Float) Float {
	return msstd_math_truncate(value)
}

// Returns the inverse hyperbolic cosine; values below 1.0 give NaN.
export fn acosh(value Float) Float {
	return libm_acosh(value)
}

// Returns the inverse hyperbolic sine.
export fn asinh(value Float) Float {
	return libm_asinh(value)
}

// Returns the inverse hyperbolic tangent; magnitudes above 1.0 give NaN.
export fn atanh(value Float) Float {
	return libm_atanh(value)
}

// Returns the real cube root, which is defined for negative values.
export fn cbrt(value Float) Float {
	return libm_cbrt(value)
}

// Returns e raised to `value` minus one, accurate for values near zero.
export fn expm1(value Float) Float {
	return libm_expm1(value)
}

// Returns the natural logarithm of one plus `value`, accurate for values near zero.
export fn log1p(value Float) Float {
	return libm_log1p(value)
}

// Reports whether the value is finite and has no fractional part.
export fn is_integer(value Float) Bool {
	return value.is_finite() and msstd_math_truncate(value) == value
}

// Reports whether the value is an integer within -(2^53 - 1) through 2^53 - 1, where
// Float represents integers exactly.
export fn is_safe_integer(value Float) Bool {
	return (
		is_integer(value) and value >= -9007199254740991.0
		and value <= 9007199254740991.0
	)
}

// Positive infinity, the Float that exceeds every finite value; negate it for negative
// infinity.
export infinity Float := 1.0 / 0.0
// NaN, the Float that is not equal to itself under IEEE rules; use `is_nan()` to detect
// it.
export nan Float := 0.0 / 0.0
// The difference between 1.0 and the next larger Float.
export epsilon Float := 2.220446049250313e-16
// The largest finite Float.
export max_float Float := 1.7976931348623157e+308
// The smallest positive Float, a subnormal value.
export min_float Float := 5e-324
// The largest Int, 2^63 - 1.
export max_int Int := 9223372036854775807
// The smallest Int, -2^63.
export min_int Int := -9223372036854775807 - 1
// 2^53 - 1, the largest Int up to which every integer is exactly representable as a
// Float.
export max_safe_integer Int := 9007199254740991
// -(2^53 - 1), the smallest Int down to which every integer is exactly representable as
// a Float.
export min_safe_integer Int := -9007199254740991
// The natural logarithm of 2.
export ln2 Float := 0.6931471805599453
// The natural logarithm of 10.
export ln10 Float := 2.302585092994046
// The base-2 logarithm of e.
export log2e Float := 1.4426950408889634
// The base-10 logarithm of e.
export log10e Float := 0.43429448190325176
// The square root of 2.
export sqrt2 Float := 1.4142135623730951
// The square root of 1/2.
export sqrt_half Float := 0.7071067811865476

fn radix_prefix(raw &Bytes, at, n UInt) Int {
	if at + 1 >= n or raw[at].to_int() != 48 { return 0 }

	p := raw[at + 1].to_int()
	if p == 120 or p == 88 { return 16 }
	if p == 111 or p == 79 { return 8 }
	if p == 98 or p == 66 { return 2 }

	return 0
}

// Returns 1 when `raw` starts with a `+` or `-` sign, else 0.
fn sign_width(raw &Bytes) UInt {
	if raw.length() == 0 { return 0 }

	first := raw[0].to_int()
	if first == 45 or first == 43 { return 1 }

	return 0
}

fn digits_below(raw &Bytes, from UInt, base Int) Bool {
	var at = from

	while at < raw.length() {
		if radix_digit(raw[at].to_int()) >= base { return false }

		at += 1
	}

	return true
}

fn valid_radix(radix Int) Bool {
	return radix == 0 or (radix >= 2 and radix <= 36)
}

fn radix_for(radix, prefixed Int) Int {
	if radix != 0 { return radix }
	if prefixed != 0 { return prefixed }

	return 10
}

// Accumulates the digits as a negative value, which holds every Int including
// min_int, and reports ERANGE past the limit for the sign.
fn accumulate_negative(raw &Bytes, from UInt, base Int, neg Bool) Int! {
	limit := if neg { min_int } else { -max_int }
	cutoff := limit / base
	cutlim := -(limit % base)
	var acc = 0
	var at = from

	while at < raw.length() {
		d := radix_digit(raw[at].to_int())
		if acc < cutoff or (acc == cutoff and d > cutlim) {
			return error(out_of_range())
		}

		acc = acc * base - d
		at += 1
	}

	return ok(acc)
}

// Parses an integer with an optional sign in a radix from 2 through 36; `_` separators
// and white space are not accepted. Radix 0 reads a `0x`, `0o` or `0b` prefix and
// otherwise uses 10. A bad digit is EBADMSG, an overflow ERANGE and an unsupported
// radix EINVAL.
export fn parse_int(text &String, radix Int = 10) Int! {
	if not valid_radix(radix) { return error(invalid_input()) }

	raw := text.view_bytes()
	sign := sign_width(raw)
	neg := sign == 1 and raw[0].to_int() == 45
	prefixed := if radix == 0 { radix_prefix(raw, sign, raw.length()) } else { 0 }
	base := radix_for(radix, prefixed)
	start := if prefixed != 0 { sign + 2 } else { sign }
	if start >= raw.length() or not digits_below(raw, start, base) {
		return error(invalid_data())
	}

	acc := accumulate_negative(raw, start, base, neg)?
	if neg { return ok(acc) }

	return ok(-acc)
}

/*
An arbitrary-precision signed integer. Use the operators + - * / % and unary - for arithmetic and < <= > >= == != for comparison.
Both operands must be BigInt (convert an Int with `big_int_of_int`), and / or % by zero is a fault.
The named methods below perform the same operations. `divide` and `remainder` return a Result for callers that want an error value instead of a fault.
*/
export extern type BigInt

// Returns an independent copy, so `var acc = base.clone()` starts an accumulator.
fn BigInt.clone() BigInt {
	return msstd_bigint_add(self, msstd_bigint_from_int(0))
}

// Returns the exact sum; arbitrary precision means it cannot overflow.
fn BigInt.add(other &BigInt) BigInt {
	return msstd_bigint_add(self, other)
}

// Returns the exact difference `self - other`; it cannot overflow.
fn BigInt.subtract(other &BigInt) BigInt {
	return msstd_bigint_subtract(self, other)
}

// Returns the exact product; it cannot overflow, though very large operands take
// proportionally longer.
fn BigInt.multiply(other &BigInt) BigInt {
	return msstd_bigint_multiply(self, other)
}

// Returns the non-negative greatest common divisor; gcd(0, 0) is zero.
// Example: `big_int_of_int(-12).gcd(big_int_of_int(18))` is `big_int_of_int(6)`.
fn BigInt.gcd(other &BigInt) BigInt {
	return msstd_bigint_gcd(self, other)
}

// Returns the non-negative least common multiple, or zero when either operand is
// zero.
fn BigInt.lcm(other &BigInt) BigInt {
	return msstd_bigint_lcm(self, other)
}

// Returns the floor of the exact integer square root; a negative receiver returns
// EINVAL.
fn BigInt.sqrt() BigInt! {
	return msstd_bigint_sqrt(self)
}

/*
Returns `self` raised to a non-negative BigInt exponent modulo a positive modulus, in 0 through modulus - 1.
A negative exponent or non-positive modulus returns EINVAL. A zero exponent gives 1 modulo modulus, including 0^0.
Reduces during exponentiation instead of constructing the full power. Variable-time; unsuitable for secret exponents.
*/
fn BigInt.pow_mod(exponent, modulus &BigInt) BigInt! {
	return msstd_bigint_pow_mod(self, exponent, modulus)
}

// Returns the multiplicative inverse modulo a positive modulus, in 0 through
// modulus - 1; a non-positive modulus returns EINVAL. No inverse gives ok(null);
// modulus 1 gives zero. Variable-time; unsuitable for secret operands.
fn BigInt.inverse_mod(modulus &BigInt) BigInt?! {
	if modulus.sign() <= 0 {
		return error(invalid_input())
	}
	return ok(msstd_bigint_inverse_mod(self, modulus))
}

// Returns the quotient truncated toward zero, so -7 divided by 2 is -3.
// A zero divisor returns EINVAL.
fn BigInt.divide(other &BigInt) BigInt! {
	return msstd_bigint_divide(self, other)
}

// Returns the remainder whose sign follows the dividend, so -7 remainder 2 is -1.
// A zero divisor returns EINVAL.
fn BigInt.remainder(other &BigInt) BigInt! {
	return msstd_bigint_remainder(self, other)
}

// Returns the quotient truncated toward zero; the `/` operator. A zero divisor is a
// programming fault; use `divide` to receive an error instead.
fn BigInt.quotient(other &BigInt) BigInt {
	return msstd_bigint_quotient(self, other)
}

// Returns the remainder whose sign follows the dividend; the `%` operator. A zero
// divisor is a programming fault; use `remainder` to receive an error instead.
fn BigInt.modulo(other &BigInt) BigInt {
	return msstd_bigint_modulo(self, other)
}

// Reports whether both values are equal; the `==` operator.
fn BigInt.equal(other &BigInt) Bool {
	return msstd_bigint_equal(self, other)
}

// Returns -1 when this value is less than `other`, 0 when equal, and 1 when
// greater.
fn BigInt.compare(other &BigInt) Int {
	return msstd_bigint_compare(self, other)
}

// Returns the lesser of this value and `other`, or this value when they compare
// equal.
fn hold BigInt.min(hold other &BigInt) &BigInt {
	return lesser(self, other)
}

// Returns the greater of this value and `other`, or this value when they compare
// equal.
fn hold BigInt.max(hold other &BigInt) &BigInt {
	return greater(self, other)
}

// Returns this value limited to `low` through `high`; `low` greater than `high` is
// a programming fault.
fn hold BigInt.clamp(hold low, high &BigInt) &BigInt {
	return clamped(self, low, high)
}

// Returns the bitwise AND using infinite-width two's-complement semantics, so
// negative operands behave as if sign-extended.
fn BigInt.bit_and(other &BigInt) BigInt {
	return msstd_bigint_bit_and(self, other)
}

// Returns the bitwise OR using infinite-width two's-complement semantics, so
// negative operands behave as if sign-extended.
fn BigInt.bit_or(other &BigInt) BigInt {
	return msstd_bigint_bit_or(self, other)
}

// Returns the bitwise XOR using infinite-width two's-complement semantics, so
// negative operands behave as if sign-extended.
fn BigInt.bit_xor(other &BigInt) BigInt {
	return msstd_bigint_bit_xor(self, other)
}

// Returns the bitwise complement using infinite-width two's-complement semantics,
// so the complement of `x` equals `-x - 1`.
fn BigInt.bit_not() BigInt {
	return msstd_bigint_bit_not(self)
}

// Returns the value with its sign flipped.
fn BigInt.negate() BigInt {
	return msstd_bigint_negate(self)
}

// Returns the absolute value, which is never negative.
fn BigInt.abs() BigInt {
	return msstd_bigint_abs(self)
}

// Returns -1, 0 or 1 as the value is negative, zero or positive.
fn BigInt.sign() Int {
	return msstd_bigint_sign(self)
}

// Returns the number of bits in the magnitude, 0 for zero.
// Example: `big_int_of_int(255).bit_length()` is 8.
fn BigInt.bit_length() Int {
	return msstd_big_bits(self)
}

// Returns `self` raised to a nonnegative `exponent`. A negative exponent returns
// EINVAL, and a result above 16777216 bits returns EOVERFLOW.
fn BigInt.pow(exponent Int) BigInt! {
	return msstd_bigint_pow(self, exponent)
}

// Shifts left by `count` bits, multiplying by two to that power. A negative count
// returns EINVAL, and a result above 16777216 bits returns EOVERFLOW.
fn BigInt.shift_left(count Int) BigInt! {
	return msstd_bigint_shift_left(self, count)
}

// Shifts right by `count` bits with floor semantics for negatives, so -5 shifted by
// 1 is -3. A negative count returns EINVAL.
fn BigInt.shift_right(count Int) BigInt! {
	return msstd_bigint_shift_right(self, count)
}

// Converts to the nearest Float, or returns null when the magnitude exceeds the
// Float range.
fn BigInt.to_float() Float? {
	value := msstd_bigint_to_float(self)
	if value.is_finite() { return value }

	return null
}

// Returns the value as an Int, or null when it is outside Int's range.
fn BigInt.to_int() Int? {
	return msstd_bigint_to_int(self)
}

// Formats the value in a radix from 2 through 36 using lowercase digits and a
// leading `-` for negatives, or null when the radix is outside 2 through 36.
fn BigInt.to_string_radix(radix Int) String? {
	if radix < 2 or radix > 36 { return null }
	return msstd_bigint_to_string_radix(self, radix)
}

// Formats the value in base 16 using lowercase digits and a leading `-` for
// negatives; it cannot fail.
fn BigInt.to_hex() String {
	return msstd_bigint_to_string_radix(self, 16)
}

// Formats the value in base 2 with a leading `-` for negatives; it cannot fail.
fn BigInt.to_binary() String {
	return msstd_bigint_to_string_radix(self, 2)
}

/*
Reports whether this value is probably prime: trial division by the primes below 100, then Miller-Rabin
with the first `rounds` primes as bases (at most 25, the primes below 100). The default 13 rounds is exact below 3.3e24.
Above that bound, `rounds` more bases are drawn from operating-system entropy, so a composite passes with odds at most 4^-rounds
even when it was built to fool fixed bases; an entropy failure is a fault.
Values below 2, including negatives, are not prime. A `rounds` of 0 is a programming fault.
*/
fn BigInt.is_probable_prime(rounds UInt = 13) Bool {
	if rounds == 0 {
		panic("is_probable_prime: rounds must be at least 1")
	}
	return bigint_probable_prime(self, rounds)
}

/*
Returns a square root of this value modulo the odd prime `modulus`, in 0 through modulus - 1, or null when the value is not a square there.
The other root is `modulus` minus the result. A modulus below 3, an even modulus, or one that is not prime returns EINVAL.
A composite modulus is not reliably detected: the call may return EINVAL, null, or a valid root, so only a prime modulus gives a trustworthy null.
*/
fn BigInt.mod_sqrt(modulus &BigInt) BigInt?! {
	return bigint_mod_sqrt(self, modulus)
}

// Converts a machine-sized integer without loss.
export fn big_int_of_int(value Int) BigInt {
	return msstd_bigint_from_int(value)
}

// Parses an integer with an optional sign in a radix from 2 through 36; `_` separators
// and white space are not accepted. Pass `max_digits` to bound the work on untrusted
// text. A bad digit or empty text is EBADMSG, more digits than `max_digits` is
// EOVERFLOW, and an unsupported radix is EINVAL.
export fn parse_big_int(text &String, radix Int = 10, max_digits UInt? = null) BigInt! {
	return msstd_bigint_parse(text, radix, max_digits)
}

// Returns n! for a non-negative n; a negative n returns EINVAL. Work and result size
// grow quickly with n.
export fn factorial(n Int) BigInt! {
	if n < 0 { return error(invalid_input()) }
	if n < 2 { return ok(msstd_bigint_from_int(1)) }

	return ok(range_product(2, n))
}

// The product of low through high inclusive, split in halves so each multiplication
// pairs similar sizes.
fn range_product(low, high Int) BigInt {
	if high - low < 16 {
		var product = msstd_bigint_from_int(low)
		for factor in low + 1..high + 1 {
			product *= msstd_bigint_from_int(factor)
		}
		return product
	}

	middle := low + (high - low) / 2
	return range_product(low, middle) * range_product(middle + 1, high)
}

// Returns the binomial coefficient "n choose k", which is 0 when k exceeds n; a
// negative n or k returns EINVAL.
export fn binomial(n, k Int) BigInt! {
	if n < 0 or k < 0 {
		return error(invalid_input())
	}
	if k > n { return ok(msstd_bigint_from_int(0)) }

	choose := if n - k < k { n - k } else { k }
	var result = msstd_bigint_from_int(1)
	for step in 0..choose {
		result = (
			result * msstd_bigint_from_int(n - step) / msstd_bigint_from_int(step + 1)
		)
	}
	return ok(result)
}
