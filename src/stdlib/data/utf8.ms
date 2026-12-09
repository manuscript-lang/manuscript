import (
	Bytes from "@std/bytes.ms",
	panic from "@std/core.ms",
)

/*
Decodes one UTF-8 scalar at a byte position without decoding or copying the entire input.
To walk forward, add each returned `width` to the position.
`decode_first` and `decode_last` examine at most four input bytes; `is_valid` checks the whole buffer.
No normalization or replacement is applied.
*/

// Tests the entire byte sequence for strict, shortest UTF-8 without allocating decoded
// text. Empty bytes are valid. Surrogates, overlong sequences, out-of-range scalars and
// incomplete sequences are invalid.
export fn is_valid(data Bytes) Bool {
	n := data.length()
	var at UInt = 0

	while at < n {
		value := decode_at(data, at, n)
		if value < 0 { return false }

		at += scalar_width(value)
	}

	return true
}

// A decoded Unicode scalar and the size of its original shortest UTF-8 encoding.
// Example: `decode_first("é".to_bytes())` returns `Utf8Scalar(scalar: 233, width: 2)`.
export type Utf8Scalar {
	// Unicode scalar value, excluding surrogates, from zero through U+10FFFF.
	scalar Int
	// Number of consumed bytes, from one through four; not a scalar index or grapheme
	// count.
	width UInt
}

// The outcome of decoding one scalar: the scalar, or why there is none. Needing more
// bytes is an ordinary outcome of reading a stream, so this is not a Result.
// Example: `decode_first(Bytes([194]))` returns `Utf8Decode.Incomplete`.
export enum Utf8Decode {
	// One scalar was decoded.
	Scalar(
		// The scalar and the number of bytes it took.
		value Utf8Scalar
	)
	// The requested sequence is malformed, overlong, a surrogate or outside Unicode.
	InvalidData
	// No bytes are available, or the selected bytes are a proper prefix of one scalar.
	Incomplete
}

// Returns the decoded scalar, or `null` when the bytes were invalid or incomplete.
fn Utf8Decode.scalar() Utf8Scalar? {
	match self {
		Scalar(value) => return value
		_ => return null
	}
}

// Internal result codes: a scalar is nonnegative, so these cannot collide with one.
INCOMPLETE := -1
INVALID := -2

// Lowest and highest allowed second byte for a lead byte; the other continuation bytes
// span 128 through 191.
fn second_low(lead Int) Int {
	if lead == 224 { return 160 }
	if lead == 240 { return 144 }

	return 128
}

fn second_high(lead Int) Int {
	if lead == 237 { return 159 }
	if lead == 244 { return 143 }

	return 191
}

// Decodes the scalar starting at start using only bytes before stop.
// Returns the scalar, INCOMPLETE when the bytes seen are a proper prefix, or INVALID.
fn decode_at(data Bytes, start, stop UInt) Int {
	if start >= stop { return INCOMPLETE }

	lead := data.get(start).to_int()
	if lead < 128 { return lead }
	if lead < 194 or lead > 244 { return INVALID }

	size := sequence_size(lead)
	var value = lead - lead_base(size)

	for step in 1..size {
		if start + step >= stop { return INCOMPLETE }

		byte := data.get(start + step).to_int()
		if not continuation_ok(byte, lead, step) { return INVALID }

		value = value * 64 + byte - 128
	}

	return value
}

// The length of the sequence a lead byte starts.
fn sequence_size(lead Int) UInt {
	if lead < 224 { return 2 }
	return if lead < 240 { 3 } else { 4 }
}

// The lead byte of a sequence of `size` bytes with no payload bits.
fn lead_base(size UInt) Int {
	if size == 2 { return 192 }
	return if size == 3 { 224 } else { 240 }
}

// Whether `byte` may sit at position `step` of a sequence led by `lead`: the second
// byte has lead-specific bounds that rule out overlongs and surrogates.
fn continuation_ok(byte, lead Int, step UInt) Bool {
	if step == 1 { return byte >= second_low(lead) and byte <= second_high(lead) }
	return byte >= 128 and byte <= 191
}

fn scalar_width(value Int) UInt {
	if value < 128 { return 1 }
	if value < 2048 { return 2 }
	if value < 65536 { return 3 }

	return 4
}

// Finds the scalar that ends at stop by trying each possible start, shortest suffix
// first.
fn decode_ending(data Bytes, stop UInt) Int {
	var incomplete = stop == 0

	for width in 1..(stop.min(4) + 1) {
		value := decode_at(data, stop - width, stop)
		if value == INCOMPLETE {
			incomplete = true
		}
		if value >= 0 and scalar_width(value) == width { return value }
	}

	return if incomplete { INCOMPLETE } else { INVALID }
}

fn decoded(value Int) Utf8Decode {
	if value == INCOMPLETE { return Utf8Decode.Incomplete }
	if value < 0 { return Utf8Decode.InvalidData }

	return Utf8Decode.Scalar(Utf8Scalar(value, scalar_width(value)))
}

/*
Decodes only the scalar beginning at absolute byte offset at (zero by default).
Later malformed bytes do not invalidate an earlier scalar. End of input returns Incomplete.
Requires at <= data.length(); an offset past the end faults.
*/
export fn decode_first(data Bytes, at UInt = 0) Utf8Decode {
	if at > data.length() {
		panic("utf8.decode_first: at must be between zero and the byte length")
	}
	return decoded(decode_at(data, at, data.length()))
}

/*
Decodes only the scalar ending at exclusive absolute byte offset end, or at the byte length when omitted.
Earlier malformed bytes do not invalidate a valid final scalar. An empty prefix returns Incomplete.
Requires end <= data.length(); an offset past the end faults. A trailing proper prefix of a scalar returns Incomplete.
*/
export fn decode_last(data Bytes, end UInt?) Utf8Decode {
	stop := end or data.length()
	if stop > data.length() {
		panic("utf8.decode_last: end must be between zero and the byte length")
	}
	return decoded(decode_ending(data, stop))
}
