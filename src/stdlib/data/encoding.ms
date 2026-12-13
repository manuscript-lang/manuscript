import (
	Bytes, BytesBuilder from "@std/bytes.ms",

	msrt_bytes_builder_with_capacity from "@std/internal/abi/runtime.ms",
	to_u8 from "@std/internal/c/int.ms",
	ASCII85_VALUES, BASE32_HEX_SYMBOLS, BASE32_HEX_VALUES, BASE32_SYMBOLS,
	BASE32_VALUES, BASE64_SYMBOLS, BASE64_URL_SYMBOLS, BASE64_URL_VALUES, BASE64_VALUES,
	HEX_SYMBOLS, HEX_VALUES from "@std/internal/encoding/tables.ms",
	NO_POS, signed from "@std/internal/runtime/count.ms",
	invalid_data, limit_exceeded from "@std/internal/runtime/errors.ms",
	ascii_json_space from "@std/internal/text/ascii.ms",
	first_non_ascii from "@std/internal/text/scan.ms",
	append_utf8, utf8_width from "@std/internal/text/utf8.ms",
)

/*
Binary-to-text encodings (ASCII85, Base32, Base64, hexadecimal) and text encodings
(UTF-16, ISO-8859-1, ASCII) over `Bytes`. Decoders return an `Error` with kind `EBADMSG`
for malformed input. Where a decoder takes `max_bytes`, output above the limit returns
`EOVERFLOW`; pass it when the input is
untrusted. `@std/data/encoding_stream.ms` has the streaming forms.
*/

// Encodes unframed ASCII85; complete groups of four zero bytes become `z`. No Adobe
// `<~`/`~>` delimiters are added. Example: `ascii85_encode("hello".to_bytes())` is
// `"BOu!rDZ"`.
export fn ascii85_encode(data &Bytes) String {
	size := data.length()
	var out = msrt_bytes_builder_with_capacity((size + 3) / 4 * 5)
	var at UInt = 0

	while at + 4 <= size {
		word := big_endian_word(data, at, 4)
		at += 4

		if word == 0 {
			out.append(b'z')
		} else {
			put_digits(out, word, 5)
		}
	}

	// A last group of fewer than four bytes is padded with zeros.
	if at < size {
		left := size - at
		put_digits(
			out, big_endian_word(data, at, left) << signed(8 * (4 - left)), left + 1
		)
	}

	return out.build().decode_utf8() or ""
}

// The `count` bytes of `data` from `at` as a big-endian number.
fn big_endian_word(data &Bytes, at, count UInt) Int {
	var word = 0
	for k in 0..count {
		word = word * 256 + data.get(at + k).to_int()
	}
	return word
}

// The byte for base-85 digit `d`.
fn digit_byte(d Int) UInt8 {
	return (33 + d).to_uint8_wrapping()
}

// Appends the first `count` of the five base-85 digits of the 32-bit `word`.
fn put_digits(var out &BytesBuilder, word Int, count UInt) Void {
	d0 := word / 52200625
	r0 := word % 52200625
	d1 := r0 / 614125
	r1 := r0 % 614125
	d2 := r1 / 7225
	r2 := r1 % 7225
	out.append(digit_byte(d0))
	out.append(digit_byte(d1))
	if count > 2 { out.append(digit_byte(d2)) }
	if count > 3 { out.append(digit_byte(r2 / 85)) }
	if count > 4 { out.append(digit_byte(r2 % 85)) }
}

/*
Decodes unframed ASCII85. ASCII bytes 0 through 32 are ignored, and `z` is valid only between groups.
Rejects Adobe delimiters, one-digit tails, invalid characters and groups that overflow 32 bits.
Decoded output above it returns `EOVERFLOW` before the output is allocated.
*/
export fn ascii85_decode(text &String, max_bytes UInt?) Bytes! {
	data := text.view_bytes()
	var state = Ascii85State(
		out: BytesBuilder(), room: (max_bytes or NO_POS), made: 0, word: 0, digits: 0
	)
	var i UInt = 0

	while i < data.length() {
		// Five digits in a row are a whole group without the per-byte state.
		if state.digits == 0 and state.fast_group(data, i)? {
			i += 5
			continue
		}

		state.step(data.get(i).to_int())?
		i += 1
	}

	return state.finish()
}

// Appends the first `count` bytes of the 32-bit `word`, most significant first.
fn put_group(var out &BytesBuilder, word Int, count UInt) Void {
	for k in 0..signed(count) {
		out.append(((word >>> (24 - 8 * k)) & 255).to_uint8_wrapping())
	}
}

// The state of an ASCII85 decode: the output, the output budget, and the group of up to
// five digits being read.
type Ascii85State {
	out BytesBuilder
	room, made, digits UInt
	word Int
}

// Fails when `count` more bytes would pass the output budget.
fn Ascii85State.check_room(count UInt) Void! {
	if count > self.room - self.made { return error(limit_exceeded()) }
}

// Reads the five digits at `data[i]` as a whole group when all are digits; returns
// whether it did. A digit is under 85 and any other byte is 255, so no byte is a digit
// exactly when the or of the five has bit 7 set.
fn var Ascii85State.fast_group(data &Bytes, i UInt) Bool! {
	if i + 5 > data.length() { return ok(false) }

	d0 := ASCII85_VALUES[data.get(i).to_int()]
	d1 := ASCII85_VALUES[data.get(i + 1).to_int()]
	d2 := ASCII85_VALUES[data.get(i + 2).to_int()]
	d3 := ASCII85_VALUES[data.get(i + 3).to_int()]
	d4 := ASCII85_VALUES[data.get(i + 4).to_int()]
	if (d0 | d1 | (d2 | d3 | d4)) >= 128 { return ok(false) }

	group := (
		(((masked(d0) * 85 + masked(d1)) * 85 + masked(d2)) * 85 + masked(d3)) * 85
		+ masked(d4)
	)
	if group > 4294967295 { return error(invalid_data()) }

	self.check_room(4)?
	put_group(self.out, group, 4)
	self.made += 4
	return ok(true)
}

// Appends the `count` bytes of the group read so far.
fn var Ascii85State.emit(count UInt) Void! {
	if self.word > 4294967295 { return error(invalid_data()) }

	self.check_room(count)?
	put_group(self.out, self.word, count)
	self.made += count
	self.word = 0
	self.digits = 0
}

// Reads one byte: whitespace is skipped, `z` is four zero bytes, and a digit joins the
// group.
fn var Ascii85State.step(c Int) Void! {
	if c <= 32 { return ok() }

	if c == 122 {
		if self.digits != 0 { return error(invalid_data()) }

		self.check_room(4)?
		put_group(self.out, 0, 4)
		self.made += 4
		return ok()
	}

	if c < 33 or c > 117 { return error(invalid_data()) }

	self.word = self.word * 85 + (c - 33)
	self.digits += 1
	if self.digits == 5 { return self.emit(4) }
}

// Ends the decode: a last group of two to four digits is padded with the highest digit.
fn move Ascii85State.finish() Bytes! {
	if self.digits == 1 { return error(invalid_data()) }

	if self.digits > 1 {
		for pad in self.digits..5 { self.word = self.word * 85 + 84 }
		self.emit(self.digits - 1)?
	}

	return ok(self.out.build())
}

// Alphabet and padding for `base32_encode` and `base32_decode`.
export type Base32Options {
	// True selects the extended hex alphabet 0-9/A-V.
	hex_alphabet Bool = false
	// False omits (or forbids) the `=` padding.
	padded Bool = true
}

// Encodes uppercase RFC 4648 Base32, using the alphabet and padding in `options`.
// Example: `base32_encode("f".to_bytes())` returns `"MY======"`.
export fn base32_encode(data &Bytes, options &Base32Options = Base32Options()) String {
	symbols := if options.hex_alphabet { BASE32_HEX_SYMBOLS } else { BASE32_SYMBOLS }
	size := data.length()
	var out = msrt_bytes_builder_with_capacity((size + 4) / 5 * 8)
	var at UInt = 0

	while at + 5 <= size {
		word := (
			data.get(at).to_int() * 4294967296 + data.get(at + 1).to_int() * 16777216
			+ data.get(at + 2).to_int() * 65536 + data.get(at + 3).to_int() * 256
			+ data.get(at + 4).to_int()
		)
		at += 5
		for k in 0..8 {
			out.append(symbols[(word >>> (35 - 5 * k)) & 31])
		}
	}

	var written = at / 5 * 8
	var accumulator = 0
	var held = 0

	for i in at..size {
		accumulator = (accumulator << 8) | data.get(i).to_int()
		held += 8

		while held >= 5 {
			held -= 5
			out.append(symbols[(accumulator >>> held) & 31])
			written += 1
		}

		accumulator = accumulator & ((1 << held) - 1)
	}

	if held > 0 {
		out.append(symbols[(accumulator << (5 - held)) & 31])
		written += 1
	}

	if options.padded {
		while written % 8 != 0 {
			out.append(b'=')
			written += 1
		}
	}

	return out.build().decode_utf8() or ""
}

/*
Decodes uppercase RFC 4648 Base32, or 0-9/A-V when `options.hex_alphabet` is true.
Padding must be exact and only at the end; `padded: false` forbids `=`. Whitespace and nonzero unused bits return `EBADMSG`.
Output exceeding it returns `EOVERFLOW`.
*/
export fn base32_decode(
	text &String, options &Base32Options = Base32Options(), max_bytes UInt?
) Bytes! {
	data := text.view_bytes()
	count := base32_symbol_count(data, options)?
	decoded := count / 8 * 5 + count % 8 * 5 / 8
	if decoded > (max_bytes or NO_POS) { return over_budget(data, count) }

	values List[Int] := if options.hex_alphabet { BASE32_HEX_VALUES } else { BASE32_VALUES }
	var out = BytesBuilder()
	var at UInt = 0

	while at + 8 <= count {
		word := base32_block(values, data, at)?
		if at == 0 { out = msrt_bytes_builder_with_capacity(decoded) }
		at += 8
		put_group(out, word >>> 8, 4)
		out.append(word.to_uint8_wrapping())
	}

	base32_tail(out, values, data, at, count)?
	return ok(out.build())
}

// The error for Base32 text that decodes past the budget; an `=` before the padding is
// bad data whatever the budget.
fn over_budget(data &Bytes, count UInt) Bytes! {
	for i in 0..count {
		if data.get(i) == b'=' { return error(invalid_data()) }
	}
	return error(limit_exceeded())
}

// Whether a last Base32 block of `tail` symbols holds whole bytes.
fn is_block_tail(tail UInt) Bool {
	return tail == 0 or tail == 2 or tail == 4 or tail == 5 or tail == 7
}

// Checks the padding of Base32 text and returns the count of symbols before it. Padding
// belongs only to padded text and completes its last block; a last block of 1, 3 or 6
// symbols holds no bytes.
fn base32_symbol_count(data &Bytes, options &Base32Options) UInt! {
	size := data.length()
	var padding UInt = 0
	while padding < size and data.get(size - 1 - padding) == b'=' { padding += 1 }

	count := size - padding
	tail := count % 8
	if not is_block_tail(tail) { return error(invalid_data()) }

	if not options.padded {
		if padding > 0 { return error(invalid_data()) }
		return ok(count)
	}

	if size % 8 != 0 or padding != (8 - tail) % 8 { return error(invalid_data()) }

	return ok(count)
}

// Reads the eight symbols at `data[at]` as one 40-bit word.
fn base32_block(values &List[Int], data &Bytes, at UInt) Int! {
	d0 := values[data.get(at).to_int()]
	d1 := values[data.get(at + 1).to_int()]
	d2 := values[data.get(at + 2).to_int()]
	d3 := values[data.get(at + 3).to_int()]
	d4 := values[data.get(at + 4).to_int()]
	d5 := values[data.get(at + 5).to_int()]
	d6 := values[data.get(at + 6).to_int()]
	d7 := values[data.get(at + 7).to_int()]
	if (d0 | d1 | (d2 | d3) | (d4 | d5 | (d6 | d7))) > 31 {
		return error(invalid_data())
	}

	return ok(
		masked(d0) * 34359738368 + masked(d1) * 1073741824 + masked(
			d2
		) * 33554432 + masked(d3) * 1048576 + masked(d4) * 32768 + masked(
			d5
		) * 1024 + masked(d6) * 32 + masked(d7)
	)
}

// Decodes the symbols `data[at..count]` of a last short block; unused bits must be
// zero.
fn base32_tail(
	var out &BytesBuilder, values &List[Int], data &Bytes, at, count UInt
) Void! {
	var accumulator = 0
	var held = 0

	for i in at..count {
		digit := values[data.get(i).to_uint64()]
		if digit == 255 { return error(invalid_data()) }

		accumulator = (accumulator << 5) | digit
		held += 5

		if held >= 8 {
			held -= 8
			out.append((accumulator >>> held).to_uint8_wrapping())
			accumulator = accumulator & ((1 << held) - 1)
		}
	}

	if accumulator != 0 { return error(invalid_data()) }
}

fn b64_has_ws(data &Bytes) Bool {
	for i in 0..data.length() {
		b := data.get(i).to_int()
		if ascii_json_space(b) { return true }
	}

	return false
}

// Encodes the last one or two bytes at `data[i]`, with `=` padding when `padded`.
fn base64_encode_tail(
	var out &BytesBuilder, symbols &List[UInt8], data &Bytes, i UInt, padded Bool
) Void {
	rem := data.length() - i
	if rem == 0 { return }

	b0 := data.get(i).to_int()
	b1 := if rem == 2 { data.get(i + 1).to_int() } else { 0 }
	out.append(symbols[(b0 >>> 2) & 63])
	out.append(symbols[(((b0 & 3) << 4) | ((b1 >>> 4) & 15)) & 63])
	if rem == 2 { out.append(symbols[((b1 & 15) << 2) & 63]) }
	if padded {
		for pad in rem..3 { out.append(b'=') }
	}
}

/*
Decodes standard Base64 by default; set `url_safe: true` for the URL-safe alphabet.
`padded: false` expects text without `=` and rejects `=`. Whitespace and nonzero unused bits are always rejected.
Malformed text returns `EBADMSG`; `max_bytes` behaves as in `base32_decode`.
*/
export fn base64_decode(
	text &String, url_safe Bool = false, padded Bool = true, max_bytes UInt?
) Bytes! {
	raw := text.view_bytes()
	layout := base64_layout(raw, padded, (max_bytes or NO_POS))?
	if layout.decoded == 0 { return ok(Bytes([])) }

	table List[Int] := if url_safe { BASE64_URL_VALUES } else { BASE64_VALUES }
	var out = msrt_bytes_builder_with_capacity(layout.decoded)
	base64_blocks(out, table, raw, layout.count)?
	base64_tail(out, table, raw, layout.count - layout.count % 4, layout.count % 4)?
	return ok(out.build())
}

// Decodes the whole four-symbol blocks in `raw[0..count]`.
fn base64_blocks(
	var out &BytesBuilder, table &List[Int], raw &Bytes, count UInt
) Void! {
	var i UInt = 0

	while i + 4 <= count {
		a := table[raw.get(i).to_uint64()]
		b := table[raw.get(i + 1).to_uint64()]
		c := table[raw.get(i + 2).to_uint64()]
		d := table[raw.get(i + 3).to_uint64()]
		if ((a | b | c | d) & 128) != 0 { return error(invalid_data()) }

		g := ((a & 63) << 18) | ((b & 63) << 12) | ((c & 63) << 6) | (d & 63)
		out.append((g >>> 16).to_uint8_wrapping())
		out.append((g >>> 8).to_uint8_wrapping())
		out.append(g.to_uint8_wrapping())
		i += 4
	}
}

// How much Base64 text holds: the count of symbols before the padding and the bytes
// they decode to.
type Base64Layout {
	count, decoded UInt
}

// Checks the padding of Base64 text against `padded` and the output budget `room`.
fn base64_layout(raw &Bytes, padded Bool, room UInt) Base64Layout! {
	n := raw.length()

	if not padded {
		if n % 4 == 1 { return error(invalid_data()) }

		decoded := (n / 4) * 3 + ((n % 4) * 6) / 8
		if decoded > room { return error(limit_exceeded()) }

		return ok(Base64Layout(count: n, decoded: decoded))
	}

	var padding UInt = 0
	while padding < n and raw.get(n - 1 - padding) == b'=' { padding += 1 }
	if padding > 2 or n % 4 != 0 { return error(invalid_data()) }

	decoded := (n / 4) * 3 - padding

	if decoded > room {
		if b64_has_ws(raw) { return error(invalid_data()) }
		return error(limit_exceeded())
	}

	return ok(Base64Layout(count: n - padding, decoded: decoded))
}

// Whether the unused low bits of the last symbol of a short Base64 block are set.
fn has_unused_bits(rem UInt, b, c Int) Bool {
	return if rem == 2 { (b & 15) != 0 } else { (c & 3) != 0 }
}

// Decodes the last two or three symbols at `raw[i]`; unused bits must be zero.
fn base64_tail(var out &BytesBuilder, table &List[Int], raw &Bytes, i, rem UInt) Void! {
	if rem < 2 { return ok() }

	a := table[raw.get(i).to_int()]
	b := table[raw.get(i + 1).to_int()]
	c := if rem == 3 { table[raw.get(i + 2).to_int()] } else { 0 }
	if ((a | b | c) & 128) != 0 or has_unused_bits(rem, b, c) {
		return error(invalid_data())
	}

	out.append((((a & 63) << 2) | ((b & 63) >>> 4)).to_uint8_wrapping())
	if rem == 3 {
		out.append(((((b & 63) << 4) | ((c & 63) >>> 2)) & 255).to_uint8_wrapping())
	}
}

// Encodes bytes as standard Base64 by default; set `url_safe: true` for URL-safe text
// and `padded: false` to omit `=`. Example:
// `base64_encode("f".to_bytes(), padded: false)` returns `"Zg"`.
//
// <!-- manuscript-example: {"mode":"fragment","given":[]} -->
// ```manuscript
// import base64_decode, base64_encode from "@std/data/encoding.ms"
//
// text := base64_encode("hello".to_bytes())  // aGVsbG8=
// print(base64_decode(text)?.decode_utf8() or "")  // hello
// ```
export fn base64_encode(data &Bytes, url_safe Bool = false, padded Bool = true) String {
	n := data.length()
	if n == 0 { return "" }

	symbols := if url_safe { BASE64_URL_SYMBOLS } else { BASE64_SYMBOLS }
	full := (n / 3) * 4
	rem := n % 3
	var out_len UInt = full
	if rem != 0 and padded { out_len += 4 }
	if rem != 0 and not padded { out_len += rem + 1 }

	var out = msrt_bytes_builder_with_capacity(out_len)
	var i UInt = 0

	while i + 3 <= n {
		g := (
			(data.get(i).to_int() << 16) | (data.get(i + 1).to_int() << 8)
			| data.get(i + 2).to_int()
		)
		out.append(symbols[(g >>> 18) & 63])
		out.append(symbols[(g >>> 12) & 63])
		out.append(symbols[(g >>> 6) & 63])
		out.append(symbols[g & 63])
		i += 3
	}

	base64_encode_tail(out, symbols, data, i, padded)
	return out.build().decode_utf8() or ""
}

// Which of 16 bytes are `0`-`9`, `a`-`f` or `A`-`F`.
fn is_hex_digit(chars Simd[UInt8, 16]) Simd[Bool, 16] {
	digit := (chars - Simd[UInt8, 16](fill: 48)) < Simd[UInt8, 16](fill: 10)
	letter := (
		(
			(chars | Simd[UInt8, 16](fill: 32)) - Simd[UInt8, 16](fill: 97)
		) < Simd[UInt8, 16](fill: 6)
	)
	return digit | letter
}

// The values 0 to 15 of 16 hex digits that `is_hex_digit` accepted.
fn hex_value(chars Simd[UInt8, 16]) Simd[UInt8, 16] {
	digit := chars - Simd[UInt8, 16](fill: 48)
	letter := (chars | Simd[UInt8, 16](fill: 32)) - Simd[UInt8, 16](fill: 87)
	return digit.select(digit < Simd[UInt8, 16](fill: 10), letter)
}

// The lowercase hex digit characters of 16 values from 0 to 15.
fn hex_digits(values Simd[UInt8, 16]) Simd[UInt8, 16] {
	digit := values + Simd[UInt8, 16](fill: 48)
	letter := values + Simd[UInt8, 16](fill: 87)
	return digit.select(values < Simd[UInt8, 16](fill: 10), letter)
}

// Decodes hexadecimal text, upper or lower case. Odd length or a non-hex character
// returns
// `EBADMSG`. `max_bytes` bounds decoded output as in `base32_decode`.
export fn hex_decode(text &String, max_bytes UInt?) Bytes! {
	data := text.view_bytes()
	half := data.length() / 2
	if half > (max_bytes or NO_POS) { return error(limit_exceeded()) }
	if data.length() % 2 != 0 { return error(invalid_data()) }

	var out List[UInt8] = [0].repeated(half)
	var i UInt = 0

	while i + 16 <= half {
		first Simd[UInt8, 16] := data.load(2 * i)
		second Simd[UInt8, 16] := data.load(2 * i + 16)
		high := first.even_lanes(second)
		low := first.odd_lanes(second)
		if not (is_hex_digit(high) & is_hex_digit(low)).all() {
			return error(invalid_data())
		}

		out.store(i, hex_value(high).shift_left(4) | hex_value(low))
		i += 16
	}

	while i < half {
		high := HEX_VALUES[data.get(2 * i).to_uint64()]
		low := HEX_VALUES[data.get(2 * i + 1).to_uint64()]
		if (high | low) > 15 { return error(invalid_data()) }

		out.set(i, (masked(high) * 16 + masked(low)).to_uint8_wrapping())
		i += 1
	}

	return ok(Bytes(out))
}

// Encodes each byte as two lowercase hexadecimal digits.
//
// <!-- manuscript-example: {"mode":"fragment","given":[]} -->
// ```manuscript
// import hex_encode from "@std/data/encoding.ms"
//
// print(hex_encode("hi".to_bytes()))  // 6869
// ```
export fn hex_encode(data &Bytes) String {
	n := data.length()
	var out List[UInt8] = [0].repeated(n * 2)
	var i UInt = 0

	while i + 16 <= n {
		lanes Simd[UInt8, 16] := data.load(i)
		high := hex_digits(lanes.shift_right(4))
		low := hex_digits(lanes & Simd[UInt8, 16](fill: 15))
		out.store(2 * i, high.interleave_low(low))
		out.store(2 * i + 16, high.interleave_high(low))
		i += 16
	}

	while i < n {
		byte := data.get(i).to_int()
		out.set(2 * i, HEX_SYMBOLS[byte / 16])
		out.set(2 * i + 1, HEX_SYMBOLS[byte % 16])
		i += 1
	}

	return Bytes(out).decode_utf8() or ""
}

// Encodes text as UTF-16 code units, little-endian unless `little_endian` is false.
// No byte order mark is written.
export fn utf16_encode(text &String, little_endian Bool = true) Bytes {
	var out = msrt_bytes_builder_with_capacity(text.length() * 2)

	for scalar in text.scalar_values() {
		if scalar < 65536 {
			append_unit(out, scalar, little_endian)
		} else {
			offset := scalar - 65536
			append_unit(out, 55296 + offset / 1024, little_endian)
			append_unit(out, 56320 + offset % 1024, little_endian)
		}
	}

	return out.build()
}

fn append_unit(var out &BytesBuilder, code Int, little_endian Bool) Void {
	if little_endian {
		out.append(to_u8(code % 256))
		out.append(to_u8(code / 256))
	} else {
		out.append(to_u8(code / 256))
		out.append(to_u8(code % 256))
	}
}

// Decodes UTF-16 bytes, little-endian unless `little_endian` is false. An odd length or
// an unpaired surrogate returns `EBADMSG`; decoded text longer than `max_bytes` UTF-8
// bytes returns `EOVERFLOW`.
export fn utf16_decode(
	data &Bytes, little_endian Bool = true, max_bytes UInt?
) String! {
	limit := (max_bytes or NO_POS)
	if data.length() % 2 != 0 { return error(invalid_data()) }

	unit_count := data.length() / 2
	var out = BytesBuilder()
	var reserved = false
	var size UInt = 0
	var index UInt = 0

	while index < unit_count {
		scalar := utf16_scalar(data, little_endian, index, unit_count)?
		index += 1
		if scalar > 65535 { index += 1 }
		size += utf8_width(scalar)
		if size > limit { return error(Error("limit exceeded", kind: "EOVERFLOW")) }

		if not reserved {
			out = msrt_bytes_builder_with_capacity(
				if unit_count < limit { unit_count } else { limit }
			)
			reserved = true
		}

		append_utf8(out, scalar)
	}

	return ok(out.build().decode_utf8() or "")
}

// The 16-bit unit at `index`.
fn utf16_unit(data &Bytes, little_endian Bool, index UInt) Int {
	low := data.get(index * 2).to_int()
	high := data.get(index * 2 + 1).to_int()
	return if little_endian { low + high * 256 } else { low * 256 + high }
}

// The scalar that starts at unit `index`: one unit, or a high and a low surrogate.
fn utf16_scalar(data &Bytes, little_endian Bool, index, unit_count UInt) Int! {
	code := utf16_unit(data, little_endian, index)
	if code >= 56320 and code < 57344 { return error(invalid_data()) }
	if code < 55296 or code >= 56320 { return ok(code) }
	if index + 1 >= unit_count { return error(invalid_data()) }

	next := utf16_unit(data, little_endian, index + 1)
	if next < 56320 or next >= 57344 { return error(invalid_data()) }

	return ok(65536 + (code - 55296) * 1024 + (next - 56320))
}

// Whether every byte is ASCII (below 0x80).
fn is_ascii_bytes(data &Bytes) Bool {
	return first_non_ascii(data, data.length(), 0) == data.length()
}

// Encodes text as ISO-8859-1, one byte per scalar. A scalar above U+00FF returns
// `EBADMSG`.
export fn latin1_encode(text &String) Bytes! {
	if is_ascii_bytes(text.view_bytes()) { return ok(text.to_bytes()) }
	return narrow(text, 255)
}

fn narrow(text &String, maximum Int) Bytes! {
	var out = msrt_bytes_builder_with_capacity(text.length())

	for scalar in text.scalar_values() {
		if scalar > maximum { return error(invalid_data()) }

		out.append(to_u8(scalar))
	}

	return ok(out.build())
}

// Decodes ISO-8859-1 bytes, mapping every byte to the scalar of the same value.
export fn latin1_decode(data &Bytes) String {
	if is_ascii_bytes(data) { return data.decode_utf8() or "" }

	var out = msrt_bytes_builder_with_capacity(data.length())

	for i in 0..data.length() {
		b := data.get(i).to_int()

		if b < 128 {
			out.append(to_u8(b))
		} else {
			out.append(to_u8(192 + b / 64))
			out.append(to_u8(128 + b % 64))
		}
	}

	return out.build().decode_utf8() or ""
}

// Encodes text as 7-bit ASCII. A scalar above U+007F returns `EBADMSG`.
export fn ascii_encode(text &String) Bytes! {
	if not is_ascii_bytes(text.view_bytes()) { return error(invalid_data()) }
	return ok(text.to_bytes())
}

// Decodes 7-bit ASCII bytes. A byte above 0x7F returns `EBADMSG`.
export fn ascii_decode(data &Bytes) String! {
	if not is_ascii_bytes(data) { return error(invalid_data()) }
	return ok(data.decode_utf8() or "")
}

// A table value known to be a digit, with its range visible to the checker of
// arithmetic.
fn masked(digit Int) Int {
	return digit & 127
}
