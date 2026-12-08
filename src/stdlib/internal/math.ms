import (
	CInt, ConstPtr, Ptr from "@std/c.ms",
	BigInt from "@std/math/math.ms",
)

export extern fn ms_wide_divide(high, low, divisor UInt64, remainder Ptr[UInt64]) UInt64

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

export extern fn msstd_bigint_equal(hold value, other BigInt) Bool

export extern fn msrt_bigint_to_string(hold value BigInt) String

export extern fn msrt_post_fault(kind Int, message String) Void

export extern fn msstd_big_bn(hold value BigInt) ConstPtr[Void]?

export extern fn msstd_big_wrap(bn Ptr[Void]?) BigInt

export extern fn msstd_bn_ctx() Ptr[Void]

export extern fn msstd_bn_must(ok CInt) Void

export extern fn msstd_bn_is_no_inverse() UInt8
