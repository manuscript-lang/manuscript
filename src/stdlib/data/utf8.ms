import (
	Bytes from "@std/bytes.ms",
	panic from "@std/core.ms",

	first_non_ascii from "@std/internal/text/scan.ms",
	UTF8_INCOMPLETE,
	UTF8_INVALID,
	utf8_decode,
	utf8_width from "@std/internal/text/utf8.ms",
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
export fn is_valid(data &Bytes) Bool {
	n := data.length()
	var at UInt = 0

	while at < n {
		at = first_non_ascii(data, n, at)
		if at >= n { break }

		value := utf8_decode(data, at, n)
		if value < 0 { return false }

		at += utf8_width(value)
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

// Finds the scalar that ends at stop by trying each possible start, shortest suffix
// first.
fn decode_ending(data &Bytes, stop UInt) Int {
	var incomplete = stop == 0

	for width in 1..(stop.min(4) + 1) {
		value := utf8_decode(data, stop - width, stop)
		if value == UTF8_INCOMPLETE {
			incomplete = true
		}
		if value >= 0 and utf8_width(value) == width { return value }
	}

	return if incomplete { UTF8_INCOMPLETE } else { UTF8_INVALID }
}

fn decoded(value Int) Utf8Decode {
	if value == UTF8_INCOMPLETE { return Utf8Decode.Incomplete }
	if value < 0 { return Utf8Decode.InvalidData }

	return Utf8Decode.Scalar(Utf8Scalar(value, utf8_width(value)))
}

/*
Decodes only the scalar beginning at absolute byte offset at (zero by default).
Later malformed bytes do not invalidate an earlier scalar. End of input returns Incomplete.
Requires at <= data.length(); an offset past the end faults.
*/
export fn decode_first(data &Bytes, at UInt = 0) Utf8Decode {
	if at > data.length() {
		panic("utf8.decode_first: at must be between zero and the byte length")
	}
	return decoded(utf8_decode(data, at, data.length()))
}

/*
Decodes only the scalar ending at exclusive absolute byte offset end, or at the byte length when omitted.
Earlier malformed bytes do not invalidate a valid final scalar. An empty prefix returns Incomplete.
Requires end <= data.length(); an offset past the end faults. A trailing proper prefix of a scalar returns Incomplete.
*/
export fn decode_last(data &Bytes, end UInt?) Utf8Decode {
	stop := end or data.length()
	if stop > data.length() {
		panic("utf8.decode_last: end must be between zero and the byte length")
	}
	return decoded(decode_ending(data, stop))
}
