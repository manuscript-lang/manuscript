import (
	BigInt,
	BinaryFloatParts,
	FloatParts,
	WideProduct,
	WordDifference,
	WordDivision,
	WordSum
) from "@std/math/math.ms"

export extern fn msstd_math_add_with_carry(left, right UInt64, carry Bool) WordSum

export extern fn msstd_math_subtract_with_borrow(
	left,
	right UInt64,
	borrow Bool,
) WordDifference

export extern fn msstd_math_multiply_wide(left, right UInt64) WideProduct

export extern fn msstd_math_divide_wide(high, low, divisor UInt64) WordDivision!

export extern fn msstd_math_remainder_wide(high, low, divisor UInt64) UInt64!

export extern fn msstd_math_frexp(value Float) BinaryFloatParts

export extern fn msstd_math_ldexp(fraction Float, exponent Int) Float

export extern fn msstd_math_modf(value Float) FloatParts

export extern fn msstd_math_ieee_remainder(left, right Float) Float from "remainder"

export extern fn msstd_bigint_inverse_mod(value, modulus BigInt) BigInt?

export extern fn msstd_math_exp2(value Float) Float from "exp2"

export extern fn msstd_math_round_to_even(value Float) Float from "rint"

export extern fn msstd_math_copy_sign(value, sign Float) Float from "copysign"

export extern fn msstd_math_sign_bit(value Float) Bool

export extern fn msstd_math_next_after(value, toward Float) Float from "nextafter"

export extern fn msstd_math_fma(left, right, addend Float) Float from "fma"

export extern fn msstd_bigint_gcd(value, other BigInt) BigInt

export extern fn msstd_bigint_lcm(value, other BigInt) BigInt

export extern fn msstd_bigint_sqrt(value BigInt) BigInt!

export extern fn msstd_bigint_pow_mod(value, exponent, modulus BigInt) BigInt!

export extern fn msstd_math_acos(value Float) Float from "acos"

export extern fn msstd_math_asin(value Float) Float from "asin"

export extern fn msstd_math_atan(value Float) Float from "atan"

export extern fn msstd_math_atan2(y, x Float) Float from "atan2"

export extern fn msstd_math_ceil(value Float) Float

export extern fn msstd_math_cos(value Float) Float from "cos"

export extern fn msstd_math_cosh(value Float) Float from "cosh"

export extern fn msstd_math_exp(value Float) Float from "exp"

export extern fn msstd_math_floor(value Float) Float

export extern fn msstd_math_hypot(left, right Float) Float from "hypot"

export extern fn msstd_math_log(value Float) Float from "log"

export extern fn msstd_math_log10(value Float) Float from "log10"

export extern fn msstd_math_log2(value Float) Float from "log2"

export extern fn msstd_math_pow(base, exponent Float) Float from "pow"

export extern fn msstd_math_remainder(left, right Float) Float from "fmod"

export extern fn msstd_math_round(value Float) Float

export extern fn msstd_math_sin(value Float) Float from "sin"

export extern fn msstd_math_sinh(value Float) Float from "sinh"

export extern fn msstd_math_sqrt(value Float) Float

export extern fn msstd_math_tan(value Float) Float from "tan"

export extern fn msstd_math_tanh(value Float) Float from "tanh"

export extern fn msstd_math_truncate(value Float) Float

export extern fn msstd_math_acosh(value Float) Float from "acosh"

export extern fn msstd_math_asinh(value Float) Float from "asinh"

export extern fn msstd_math_atanh(value Float) Float from "atanh"

export extern fn msstd_math_cbrt(value Float) Float from "cbrt"

export extern fn msstd_math_expm1(value Float) Float from "expm1"

export extern fn msstd_math_log1p(value Float) Float from "log1p"

export extern fn msstd_math_is_integer(value Float) Bool

export extern fn msstd_math_is_safe_integer(value Float) Bool

export extern fn msrt_bits_bit_and(left, right Int) Int

export extern fn msrt_bits_bit_or(left, right Int) Int

export extern fn msrt_bits_bit_xor(left, right Int) Int

export extern fn msrt_bits_shift_left(value, count Int) Int

export extern fn msrt_bits_shift_right(value, count Int) Int

export extern fn msrt_bits_shift_right_unsigned(value, count Int) Int

export extern fn msrt_bits_rotate_left(value, count Int) Int

export extern fn msrt_bits_rotate_right(value, count Int) Int

export extern fn msrt_bits_count_ones(value Int) Int

export extern fn msrt_bits_leading_zeros(value Int) Int

export extern fn msrt_bits_trailing_zeros(value Int) Int

export extern fn msrt_bits_wrapping_add(left, right Int) Int

export extern fn msrt_bits_wrapping_subtract(left, right Int) Int

export extern fn msrt_bits_wrapping_multiply(left, right Int) Int

export extern fn msrt_numbers_parse_float(text String) Float!

export extern fn msrt_numbers_parse_int(text String, radix Int) Int!

export extern fn msstd_bigint_add(value, other BigInt) BigInt

export extern fn msstd_bigint_subtract(value, other BigInt) BigInt

export extern fn msstd_bigint_multiply(value, other BigInt) BigInt

export extern fn msstd_bigint_divide(value, other BigInt) BigInt!

export extern fn msstd_bigint_remainder(value, other BigInt) BigInt!

export extern fn msstd_bigint_compare(value, other BigInt) Int

export extern fn msstd_bigint_bit_and(value, other BigInt) BigInt

export extern fn msstd_bigint_bit_or(value, other BigInt) BigInt

export extern fn msstd_bigint_bit_xor(value, other BigInt) BigInt

export extern fn msstd_bigint_bit_not(value BigInt) BigInt

export extern fn msstd_bigint_negate(value BigInt) BigInt

export extern fn msstd_bigint_abs(value BigInt) BigInt

export extern fn msstd_bigint_sign(value BigInt) Int

export extern fn msstd_bigint_pow(value BigInt, exponent Int) BigInt!

export extern fn msstd_bigint_shift_left(value BigInt, count Int) BigInt!

export extern fn msstd_bigint_shift_right(value BigInt, count Int) BigInt!

export extern fn msstd_bigint_to_float(value BigInt) Float

export extern fn msstd_bigint_to_int(value BigInt) Int?

export extern fn msstd_bigint_to_string_radix(value BigInt, radix Int) String

export extern fn msstd_bigint_from_int(value Int) BigInt

export extern fn msstd_bigint_parse(text String, radix Int, max_digits Int?) BigInt!
