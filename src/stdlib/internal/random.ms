import (
	Bytes, BytesBuilder from "@std/bytes.ms",
	bit_and,
	bit_or,
	bit_xor,
	max_int,
	min_int,
	shift_left,
	shift_right_unsigned,
	wrapping_add,
	wrapping_subtract from "@std/math/math.ms",
)

// The operating system's entropy: exactly `count` bytes, `count` from 0 through 16 MiB.
export extern fn msstd_random_os_bytes(count Int) Bytes!

// 64 bits of operating system entropy without heap allocation.
extern fn msstd_random_os_u64() Int!

// The stamp `millis * 4096 + sequence` of the next version-7 UUID made at `millis`,
// strictly greater than every earlier one. A new millisecond starts the sequence at
// `seed` modulo 2048.
export extern fn msstd_random_v7_next(millis, seed Int) Int

export fn invalid_input() Error {
	return Error("random: invalid input", kind: "EINVAL")
}

// Returns an unbiased integer from `min` up to `min + width`, where `width` is the
// 64-bit pattern of a positive count. Draws 64-bit words shifted to the width's bit
// length and redraws those at or past the width.
fn draw_below(min, width Int) Int! {
	var bits = 0
	var rest = width

	while rest != 0 {
		rest = shift_right_unsigned(rest, 1)
		bits += 1
	}

	shift := 64 - bits

	while true {
		raw := msstd_random_os_u64()?
		n := shift_right_unsigned(raw, shift)

		// Unsigned comparison: flipping the sign bit orders the 64-bit patterns as
		// signed Ints.
		if bit_xor(n, min_int) < bit_xor(width, min_int) {
			return ok(wrapping_add(min, n))
		}
	}
}

// An integer at least `min` and below `max_exclusive` (below the largest Int when
// null).
export fn draw_int(min Int, max_exclusive Int?) Int! {
	max := max_exclusive or max_int
	if min >= max { return error(invalid_input()) }

	return draw_below(min, wrapping_subtract(max, min))
}

fn hex_byte(value Int) UInt8 {
	return if value < 10 { (48 + value).to_uint8() or 0 } else { (87 + value).to_uint8() or 0 }
}

// A version-4 UUID.
export fn draw_uuid() String! {
	data := msstd_random_os_bytes(16)?
	var out = BytesBuilder()

	for i in 0..16 {
		var byte = data.get(i).to_int()
		if i == 6 {
			byte = bit_or(bit_and(byte, 15), 64)
		}
		if i == 8 {
			byte = bit_or(bit_and(byte, 63), 128)
		}
		if i == 4 or i == 6 or i == 8 or i == 10 {
			out.append(45)
		}
		out.append(hex_byte(byte / 16))
		out.append(hex_byte(byte % 16))
	}

	return ok(out.build().decode_utf8() or "")
}

// A Float at least 0.0 and below 1.0 with 53 random bits.
export fn draw_float() Float! {
	bits := draw_below(0, shift_left(1, 53))?
	return ok(bits.to_float() / 9007199254740992.0)
}

// `values` shuffled in place by a Fisher-Yates pass.
export fn draw_shuffle[T](move values List[T]) List[T]! {
	var out = values
	var index = out.length() - 1

	while index > 0 {
		out.swap(index, draw_below(0, index + 1)?)
		index -= 1
	}

	return ok(out)
}

// A uniformly chosen item, or null for an empty list.
export fn draw_choice[T](hold values List[T]) &T?! {
	if values.is_empty() { return ok(null) }

	at := draw_below(0, values.length())?
	return ok(values[at])
}
