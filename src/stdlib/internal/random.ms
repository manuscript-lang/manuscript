// ms: allow_effect ffi
// ms: allow_effect std.random.read

import (
	Bytes, BytesBuilder from "@std/bytes.ms",
	CInt, CSize, Ptr, pointer_to from "@std/c.ms",
	wrapping_add, wrapping_subtract from "@std/math/bits.ms",
	max_int, min_int from "@std/math/math.ms",

	msrt_bytes_from_ptr from "@std/internal/c_bytes.ms",
	invalid_input from "@std/internal/errors.ms",
)

extern fn RAND_bytes(buf Ptr[Void], num CInt) CInt

extern fn malloc(size CSize) Ptr[Void]?

extern fn free(ptr Ptr[Void]) Void

// The stamp `millis * 4096 + sequence` of the next version-7 UUID made at `millis`,
// strictly greater than every earlier one. A new millisecond starts the sequence at
// `seed` modulo 2048.
export extern fn msstd_random_v7_next(millis, seed Int) Int

fn source_failed() Error {
	return Error("the operating system's random source failed", kind: "EIO")
}

// The operating system's entropy: exactly `count` bytes, `count` from 0 through 16 MiB.
// ms: effect std.random.read
export fn os_bytes(count UInt) Bytes! {
	if count > 16777216 { return error(invalid_input()) }
	if count == 0 { return ok(Bytes([])) }

	raw := malloc(count)
	if raw == null { return error(source_failed()) }

	c_len := (count.to_int() or 0).to_int32() or 0

	if RAND_bytes(raw, c_len) != 1 {
		free(raw)
		return error(source_failed())
	}

	u8 Ptr[UInt8] := raw
	out := msrt_bytes_from_ptr(u8.as_const(), count)
	free(raw)
	return ok(out)
}

// 64 bits of operating system entropy without heap allocation.
fn os_u64() Int! {
	var value = 0
	if RAND_bytes(pointer_to(value), 8) != 1 { return error(source_failed()) }

	return ok(value)
}

// Returns an unbiased integer from `min` up to `min + width`, where `width` is the
// 64-bit pattern of a positive count. Draws 64-bit words shifted to the width's bit
// length and redraws those at or past the width.
fn draw_below(min, width Int) Int! {
	var bits = 0
	var rest = width

	while rest != 0 {
		rest = rest >>> 1
		bits += 1
	}

	shift := 64 - bits

	while true {
		raw := os_u64()?
		n := raw >>> shift

		// Unsigned comparison: flipping the sign bit orders the 64-bit patterns as
		// signed Ints.
		if (n ^ min_int) < (width ^ min_int) {
			return ok(wrapping_add(min, n))
		}
	}
}

// An integer at least `min` and below `max_exclusive` (below the largest Int when
// null).
// ms: effect std.random.read
export fn draw_int(min Int, max_exclusive Int?) Int! {
	max := max_exclusive or max_int
	if min >= max { return error(invalid_input()) }

	return draw_below(min, wrapping_subtract(max, min))
}

fn hex_byte(value Int) UInt8 {
	return if value < 10 { (48 + value).to_uint8() or 0 } else { (87 + value).to_uint8() or 0 }
}

UUID_BYTES UInt := 16

// A version-4 UUID.
// ms: effect std.random.read
export fn draw_uuid() String! {
	data := os_bytes(UUID_BYTES)?
	var out = BytesBuilder()

	for i in 0..UUID_BYTES {
		var byte = data.get(i).to_int()
		if i == 6 {
			byte = (byte & 15) | 64
		}
		if i == 8 {
			byte = (byte & 63) | 128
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
// ms: effect std.random.read
export fn draw_float() Float! {
	bits := draw_below(0, 1 << 53)?
	return ok(bits.to_float() / 9007199254740992.0)
}

// `values` shuffled in place by a Fisher-Yates pass.
// ms: effect std.random.read
export fn draw_shuffle[T](move values List[T]) List[T]! {
	var out = values
	var remaining = out.length()

	while remaining > 1 {
		out.swap(remaining - 1, draw_index(remaining)?)
		remaining -= 1
	}

	return ok(out)
}

// A uniformly chosen position below `count`.
fn draw_index(count UInt) UInt! {
	drawn := draw_below(0, count.to_int() or 0)?
	return ok(drawn.to_uint64() or 0)
}

// A uniformly chosen item, or null for an empty list.
// ms: effect std.random.read
export fn draw_choice[T](hold values List[T]) &T?! {
	if values.is_empty() { return ok(null) }

	at := draw_index(values.length())?
	return ok(values[at])
}
