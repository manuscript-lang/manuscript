import (
	CInt, ConstPtr, Ptr from "@std/c.ms",
	BigInt from "@std/math/math.ms",
)

// OpenSSL's BIGNUM and BN_CTX.
export extern type Bignum

export extern type BnCtx

export extern fn BN_set_negative(b Ptr[Bignum], n CInt) Void

export extern fn BN_bn2lebinpad(a ConstPtr[Bignum], to Ptr[UInt8], tolen CInt) CInt

export extern fn BN_lebin2bn(s ConstPtr[UInt8], len CInt, ret Ptr[Bignum]?) Ptr[Bignum]?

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

export extern fn msstd_bigint_equal(hold value, other BigInt) Bool

export extern fn msrt_bigint_to_string(hold value BigInt) String

export extern fn msrt_post_fault(kind Int, message String) Void

export extern fn msstd_big_bn(hold value BigInt) ConstPtr[Bignum]?

export extern fn msstd_big_wrap(bn Ptr[Bignum]?) BigInt

export extern fn msstd_bn_ctx() Ptr[BnCtx]

export extern fn msstd_bn_must(ok CInt) Void

export extern fn msstd_bn_is_no_inverse() UInt8
