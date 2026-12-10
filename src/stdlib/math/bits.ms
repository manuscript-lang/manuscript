// ms: allow_effect ffi

import (
	pointer_to from "@std/c.ms",

	invalid_input, out_of_range from "@std/internal/runtime/errors.ms",
	ms_wide_divide,
	msrt_bits_count_ones,
	msrt_bits_leading_zeros,
	msrt_bits_rotate_left,
	msrt_bits_rotate_right,
	msrt_bits_trailing_zeros,
	msrt_bits_wrapping_add,
	msrt_bits_wrapping_multiply,
	msrt_bits_wrapping_subtract from "@std/internal/runtime/math.ms",
)

/*
Bit manipulation, wrapping arithmetic and 128-bit word arithmetic on `Int` and `UInt64`: rotations, bit counts and reversal,
`add_with_carry`, `subtract_with_borrow`, `multiply_wide`, `divide_wide`, and wrapping add, subtract and multiply that
wrap instead of faulting on overflow. For floating-point math, parsing and `BigInt` see `@std/math/math.ms`.
*/

// Rotates the 64-bit pattern toward the high end; any `count` is reduced modulo 64.
export fn rotate_left(value, count Int) Int {
	return msrt_bits_rotate_left(value, count)
}

// Rotates the 64-bit pattern toward the low end; any `count` is reduced modulo 64.
export fn rotate_right(value, count Int) Int {
	return msrt_bits_rotate_right(value, count)
}

// Counts the set bits in the 64-bit pattern.
export fn count_ones(value Int) Int {
	return msrt_bits_count_ones(value)
}

// Counts the zero bits above the highest set bit; zero has 64.
export fn leading_zeros(value Int) Int {
	return msrt_bits_leading_zeros(value)
}

// Counts the zero bits below the lowest set bit; zero has 64.
export fn trailing_zeros(value Int) Int {
	return msrt_bits_trailing_zeros(value)
}

// Reverses all 64 bits of the two's-complement pattern; reversing twice returns
// `value`.
export fn reverse_bits(value Int) Int {
	x := reverse_bytes(value)
	nibbles := ((x >>> 4) & 0x0F0F0F0F0F0F0F0F) | ((x & 0x0F0F0F0F0F0F0F0F) << 4)
	pairs := (
		((nibbles >>> 2) & 0x3333333333333333) | ((nibbles & 0x3333333333333333) << 2)
	)
	return ((pairs >>> 1) & 0x5555555555555555) | ((pairs & 0x5555555555555555) << 1)
}

// Reverses the eight bytes of the 64-bit pattern, keeping bit order within each byte;
// independent of host byte order.
export fn reverse_bytes(value Int) Int {
	bytes := ((value >>> 8) & 0x00FF00FF00FF00FF) | ((value & 0x00FF00FF00FF00FF) << 8)
	halves := (
		((bytes >>> 16) & 0x0000FFFF0000FFFF) | ((bytes & 0x0000FFFF0000FFFF) << 16)
	)
	return msrt_bits_rotate_left(halves, 32)
}

// The wrapped sum and output carry from `add_with_carry`; `add_with_carry(1, 2).sum` is
// 3.
export type WordSum {
	// The low 64 bits of left + right + input carry.
	sum UInt64
	// True when the unsigned mathematical sum exceeds UInt64's range.
	carry Bool
}

// The wrapped difference and output borrow from `subtract_with_borrow`;
// `subtract_with_borrow(5, 2).difference` is 3.
export type WordDifference {
	// The low 64 bits of left - right - input borrow.
	difference UInt64
	// True when the unsigned mathematical difference is negative.
	borrow Bool
}

// An exact unsigned 128-bit product from `multiply_wide`; `multiply_wide(2, 3)` has
// high 0 and low 6.
export type WideProduct {
	// The upper 64 bits of the product.
	high UInt64
	// The lower 64 bits of the product.
	low UInt64
}

// A quotient and remainder from `divide_wide`; `divide_wide(0, 7, 3)` gives quotient 2
// and remainder 1.
export type WordDivision {
	// The unsigned quotient, guaranteed to fit in 64 bits.
	quotient UInt64
	// The unsigned remainder, smaller than the divisor.
	remainder UInt64
}

// Adds two unsigned 64-bit words and an optional input `carry`; returns the wrapped sum
// and output carry.
export fn add_with_carry(left, right UInt64, carry Bool = false) WordSum {
	max_u64 UInt64 := 18446744073709551615
	var sum UInt64 = 0
	var carry_out = false

	if left > max_u64 - right {
		sum = left - (max_u64 - right) - 1
		carry_out = true
	} else {
		sum = left + right
	}

	if carry {
		if sum == max_u64 {
			sum = 0
			carry_out = true
		} else {
			sum += 1
		}
	}

	return WordSum(sum: sum, carry: carry_out)
}

// Subtracts `right` and an optional input `borrow` from `left`; returns the wrapped
// difference and output borrow.
export fn subtract_with_borrow(left, right UInt64, borrow Bool = false) WordDifference {
	max_u64 UInt64 := 18446744073709551615
	var diff UInt64 = 0
	var borrow_out = false

	if left < right {
		diff = max_u64 - (right - left) + 1
		borrow_out = true
	} else {
		diff = left - right
	}

	if borrow {
		if diff == 0 {
			diff = max_u64
			borrow_out = true
		} else {
			diff -= 1
		}
	}

	return WordDifference(difference: diff, borrow: borrow_out)
}

// Multiplies two unsigned 64-bit words exactly, returning the upper and lower 64-bit
// words.
export fn multiply_wide(left, right UInt64) WideProduct {
	half UInt64 := 4294967296
	a0 := left % half
	a1 := left / half
	b0 := right % half
	b1 := right / half
	p00 := a0 * b0
	p01 := a0 * b1
	p10 := a1 * b0
	p11 := a1 * b1
	mid := (p01 % half) + (p10 % half) + (p00 / half)
	low := (mid % half) * half + (p00 % half)
	high := p11 + (p01 / half) + (p10 / half) + (mid / half)
	return WideProduct(high: high, low: low)
}

// Divides the unsigned 128-bit value high * 2^64 + low by divisor, returning a 64-bit
// quotient and remainder. A zero divisor returns EINVAL; otherwise high >= divisor
// returns ERANGE because the quotient cannot fit.
export fn divide_wide(high, low, divisor UInt64) WordDivision! {
	if divisor == 0 { return error(invalid_input()) }
	if high >= divisor {
		return error(out_of_range())
	}

	var rem UInt64 = 0
	quot := ms_wide_divide(high, low, divisor, pointer_to(rem))
	return ok(WordDivision(quotient: quot, remainder: rem))
}

// Returns the remainder of the unsigned 128-bit value high * 2^64 + low divided by
// divisor. A zero divisor returns EINVAL; any nonzero divisor is valid, even when the
// quotient would not fit in 64 bits.
export fn remainder_wide(high, low, divisor UInt64) UInt64! {
	if divisor == 0 { return error(invalid_input()) }

	var rem UInt64 = 0
	void ms_wide_divide(high % divisor, low, divisor, pointer_to(rem))
	return ok(rem)
}

// Adds with two's-complement wraparound instead of faulting on overflow.
export fn wrapping_add(left, right Int) Int {
	return msrt_bits_wrapping_add(left, right)
}

// Subtracts with two's-complement wraparound instead of faulting on overflow.
export fn wrapping_subtract(left, right Int) Int {
	return msrt_bits_wrapping_subtract(left, right)
}

// Multiplies with two's-complement wraparound instead of faulting on overflow.
export fn wrapping_multiply(left, right Int) Int {
	return msrt_bits_wrapping_multiply(left, right)
}
