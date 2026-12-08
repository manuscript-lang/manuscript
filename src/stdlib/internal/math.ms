import (
	ConstPtr, Ptr from "@std/c.ms",
	BigInt from "@std/math/math.ms",
)

export extern fn ms_wide_divide(high, low, divisor UInt64, remainder Ptr[UInt64]) UInt64

export extern fn msstd_bigint_inverse_mod(hold value, modulus BigInt) BigInt?

export extern fn msstd_bigint_gcd(hold value, other BigInt) BigInt

export extern fn msstd_bigint_pow_mod(hold value, exponent, modulus BigInt) BigInt!

export extern fn msstd_math_ceil(value Float) Float

export extern fn msstd_math_floor(value Float) Float

export extern fn msstd_math_sqrt(value Float) Float

export extern fn msstd_math_truncate(value Float) Float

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

export extern fn msstd_bigint_add(hold value, other BigInt) BigInt

export extern fn msstd_bigint_subtract(hold value, other BigInt) BigInt

export extern fn msstd_bigint_multiply(hold value, other BigInt) BigInt

// The `/` of two BigInts: the truncating quotient. A zero divisor faults, as `divide`
// reports it.
export extern fn msstd_bigint_quotient(hold value, other BigInt) BigInt

// The `%` of two BigInts: the remainder with the dividend's sign. A zero divisor
// faults.
export extern fn msstd_bigint_modulo(hold value, other BigInt) BigInt

// The `==` of two BigInts.
export extern fn msstd_bigint_equal(hold value, other BigInt) Bool

export extern fn msstd_bigint_compare(hold value, other BigInt) Int

export extern fn msstd_bigint_negate(hold value BigInt) BigInt

export extern fn msstd_bigint_from_int(value Int) BigInt

export extern fn msstd_bigint_from_u64(value Int) BigInt

export extern fn msstd_bigint_from_seconds_nanos(seconds, nanoseconds Int) BigInt

export extern fn msrt_bigint_to_string(hold value BigInt) String

export extern fn msstd_big_sign(hold value BigInt) Int

export extern fn msstd_big_bits(hold value BigInt) Int

export extern fn msstd_big_abs(value BigInt) BigInt

export extern fn msstd_big_is_pow2(hold value BigInt) UInt8

export extern fn msstd_big_lshift(value BigInt, count Int) BigInt

export extern fn msstd_big_rshift_mag(value BigInt, count Int) BigInt

export extern fn msstd_big_to_le(hold value BigInt, dst Ptr[UInt8], len Int) Int

export extern fn msstd_big_from_le(neg UInt8, src ConstPtr[UInt8], len Int) BigInt
