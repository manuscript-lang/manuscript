// conform: tags=numbers,tier-stdlib
// conform: phase=run
// The bit operations, wrapping arithmetic, bit counts and Float rounding of @std/math are
// one instruction each, not runtime calls. Edge values must not change: negative values,
// counts of 0 and 63, a rotation by a negative count, and the counts of 0 and -1.
import (
	bit_and,
	bit_or,
	bit_xor,
	ceil,
	count_ones,
	floor,
	leading_zeros,
	rotate_left,
	rotate_right,
	shift_left,
	shift_right,
	shift_right_unsigned,
	sqrt,
	trailing_zeros,
	truncate,
	wrapping_add,
	wrapping_multiply,
	wrapping_subtract
) from "@std/math/math.ms"

fn show(label String, value Int) Void {
	print(f"{label} {value}\n")
}

fn main() Int {
	values := [0, 1, -1, 255, -256, 4294967295, 9223372036854775807, -9223372036854775807 - 1]

	for v in values {
		show("and", bit_and(v, 0x0f0f0f0f))
		show("or", bit_or(v, 0x0f0f0f0f))
		show("xor", bit_xor(v, 0x5555))
		show("shl0", shift_left(v, 0))
		show("shl63", shift_left(v, 63))
		show("shr1", shift_right(v, 1))
		show("shr63", shift_right(v, 63))
		show("ushr1", shift_right_unsigned(v, 1))
		show("ushr63", shift_right_unsigned(v, 63))
		show("rotl", rotate_left(v, 13))
		show("rotr", rotate_right(v, 13))
		show("rotl-neg", rotate_left(v, -3))
		show("rotl64", rotate_left(v, 64))
		show("ones", count_ones(v))
		show("clz", leading_zeros(v))
		show("ctz", trailing_zeros(v))
		show("wadd", wrapping_add(v, 9223372036854775807))
		show("wsub", wrapping_subtract(v, 9223372036854775807))
		show("wmul", wrapping_multiply(v, 6364136223846793005))
	}

	for f in [0.0, -0.0, 2.5, -2.5, 3.0, 0.1, -7.9, 1e300] {
		print(f"{sqrt(f.abs())} {floor(f)} {ceil(f)} {truncate(f)}\n")
	}

	return 0
}
