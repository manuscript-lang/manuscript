import (
	Ptr from "@std/c.ms",
	BigInt from "@std/math/math.ms",
)

export extern fn ms_wide_divide(high, low, divisor UInt64, remainder Ptr[UInt64]) UInt64

export extern fn msstd_bigint_inverse_mod(value, modulus BigInt) BigInt?

export extern fn msstd_bigint_gcd(value, other BigInt) BigInt

export extern fn msstd_bigint_lcm(value, other BigInt) BigInt

export extern fn msstd_bigint_sqrt(value BigInt) BigInt!

export extern fn msstd_bigint_pow_mod(value, exponent, modulus BigInt) BigInt!

export extern fn msstd_math_ceil(value Float) Float

export extern fn msstd_math_floor(value Float) Float

export extern fn msstd_math_sqrt(value Float) Float

export extern fn msstd_math_truncate(value Float) Float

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
