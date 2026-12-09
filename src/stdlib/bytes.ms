import (
	ConstPtr from "@std/c.ms",
	panic from "@std/core.ms",

	memcmp,
	msrt_bytes_concat,
	msrt_bytes_copy,
	msrt_bytes_decode_utf8,
	msrt_bytes_decode_utf8_take,
	msrt_bytes_find,
	msrt_bytes_index_of_byte,
	msrt_bytes_read_word,
	msrt_bytes_rfind,
	msrt_bytesbuilder_clear,
	msrt_bytesbuilder_drain_string,
	msrt_bytesbuilder_reserve,
	msrt_bytesbuilder_set,
	msrt_float32_from_bits,
	msrt_float32_to_bits,
	msrt_float_from_bits,
	msrt_float_to_bits from "@std/internal/bytes.ms",
	out_of_range from "@std/internal/errors.ms",
)

// An immutable sequence of bytes, such as `"hello".to_bytes()`. Use `decode_utf8()` to
// read text; invalid UTF-8 returns `null`. Indices and slice bounds count bytes from
// zero.
// ms: data
export extern type Bytes

// The bytes themselves, copied.
fn Bytes.as_bytes() Bytes {
	return self.clone()
}

// Copies byte storage without changing the receiver.
fn Bytes.clone() Bytes {
	return self.concat(self.view(0, 0))
}

// Decodes the bytes as UTF-8 text, or returns `null` when they are not valid. The bytes
// move into the string without a copy, so the receiver is consumed; `decode_utf8`
// borrows and copies instead.
fn move Bytes.into_string() String? {
	return msrt_bytes_decode_utf8_take(self)
}

// Tests whether `value` occurs as a byte subsequence.
fn Bytes.contains(value Bytes) Bool {
	return msrt_bytes_find(self, value) >= 0
}

/*
Splits at every occurrence of `separator` and returns the parts as a new list.
Empty parts are kept, so empty data with a nonempty separator yields one empty Bytes.
An empty separator yields one Bytes per byte, and no parts for empty data.
*/
fn Bytes.split(separator Bytes) List[Bytes] {
	n := self.length()
	sep_len := separator.length()

	if sep_len == 0 {
		var zero_parts = List[Bytes](reserve: n)
		for i in 0..n {
			zero_parts.append(self.view(i, i + 1).clone())
		}
		return zero_parts
	}

	var parts = List[Bytes]()
	var start UInt = 0

	while start <= n {
		var found UInt? = null

		if sep_len == 1 {
			found = msrt_bytes_index_of_byte(self, separator[0].to_int(), start)
		} else {
			rel := msrt_bytes_find(self.view(start, n), separator).to_uint64()
			if rel != null { found = start + rel }
		}

		pos := found

		if pos == null {
			parts.append(self.view(start, n).clone())
			break
		}

		parts.append(self.view(start, pos).clone())
		start = pos + sep_len
	}

	return parts
}

/*
Selects [start, end) in bytes.
Bounds outside 0 <= start <= end <= length() return an `Error` of kind `ERANGE`.
The result is a new copy; `view` borrows instead.
*/
fn Bytes.slice(start, end UInt) Bytes! {
	if end < start or end > self.length() {
		return error(out_of_range())
	}
	return ok(self.view(start, end).clone())
}

/*
Borrows [start, end) of the receiver without copying.
Bounds outside 0 <= start <= end <= length() raise a fault. Like `xs[i]`, the result borrows
the receiver, which cannot change while the view is used; `.clone()` keeps the bytes.
*/
fn hold Bytes.view(start, end UInt) &Bytes { ... }

// Returns an unsigned byte. An
// out-of-range index raises a fault.
fn Bytes.get(index UInt) UInt8 {
	return self[index]
}

// Returns an unsigned byte, or `default` when the index is out of range.
fn Bytes.get_or(index UInt, default UInt8) UInt8 {
	if index < self.length() {
		return self[index]
	}
	return default
}

// Returns the first matching byte offset or `null`; empty `value` matches at zero.
fn Bytes.index_of(value Bytes) UInt? {
	return msrt_bytes_find(self, value).to_uint64()
}

// Returns the first offset at or after `start` holding the byte `value`, or `null`.
// A `start` past length() gives `null`.
fn Bytes.index_of_byte(value UInt8, start UInt = 0) UInt? {
	return msrt_bytes_index_of_byte(self, value.to_int(), start)
}

// Returns the last matching byte offset or `null`; empty `value` matches at
// length().
fn Bytes.last_index_of(value Bytes) UInt? {
	return msrt_bytes_rfind(self, value).to_uint64()
}

// Tests whether the receiver begins with these bytes.
// ms: allow_effect ffi
fn Bytes.starts_with(prefix Bytes) Bool {
	n := prefix.length()
	return n <= self.length() and memcmp(self.data(), prefix.data(), n) == 0
}

// Tests whether the receiver ends with these bytes.
// ms: allow_effect ffi
fn Bytes.ends_with(suffix Bytes) Bool {
	n := suffix.length()
	return (
		n <= self.length()
		and memcmp(
			self.view(self.length() - n, self.length()).data(), suffix.data(), n
		) == 0
	)
}

// The first byte's address, valid while the receiver is alive and unchanged.
fn Bytes.data() ConstPtr[UInt8] { ... }

// Returns a reversed copy without changing the receiver.
fn Bytes.reversed() Bytes {
	n := self.length()
	var out = BytesBuilder()
	for at in 0..n {
		out.append(self[n - 1 - at])
	}
	return out.build()
}

// Returns a copy with one byte replaced.
// An out-of-range index faults.
fn Bytes.with_value(index UInt, value UInt8) Bytes {
	var out = BytesBuilder()
	out.reserve(self.length())
	out.append_bytes(self)
	msrt_bytesbuilder_set(out, index, value.to_int())
	return out.build()
}

// Tests whether the receiver contains no bytes.
fn Bytes.is_empty() Bool { ... }

// Returns a fresh mutable list of unsigned byte values; changing it leaves the
// Bytes unchanged.
fn Bytes.values() List[UInt8] {
	return msrt_bytes_copy(self)
}

// Returns concatenated bytes without changing either operand.
fn Bytes.concat(other Bytes) Bytes {
	return msrt_bytes_concat(self, other)
}

// Returns the number of bytes, not the number of Unicode characters.
fn Bytes.length() UInt { ... }

// Decodes valid UTF-8 as text, or returns `null` when the bytes are invalid.
fn Bytes.decode_utf8() String? {
	return msrt_bytes_decode_utf8(self)
}

// Decodes [start, end) as `decode_utf8` does, without copying the range into a new
// Bytes first. Bounds outside 0 <= start <= end <= length() raise a fault.
fn Bytes.decode_utf8_range(start, end UInt) String? {
	n := self.length()
	if end < start or end > n {
		panic(f"Bytes.decode_utf8_range: bounds {start}..{end} are outside 0..{n}")
	}
	return self.view(start, end).decode_utf8()
}

// Reads one signed byte at `at`; a missing byte returns an `Error` of kind
// `ERANGE`. Offsets are absolute, so a negative `at` is out of range.
fn Bytes.int8(at UInt) Int8! {
	raw := msrt_bytes_read_word(self, at, 1, true)?
	return ok(signed(raw, 128).to_int8() or 0)
}

// Reads one unsigned byte at `at`; a missing byte returns an `Error` of kind
// `ERANGE`.
fn Bytes.uint8(at UInt) UInt8! {
	raw := msrt_bytes_read_word(self, at, 1, true)?
	return ok(raw.to_uint8() or 0)
}

// Reads a signed 16-bit little-endian integer from two bytes at `at`; missing bytes
// return an `Error` of kind `ERANGE`.
fn Bytes.int16_le(at UInt) Int16! {
	raw := msrt_bytes_read_word(self, at, 2, true)?
	return ok(signed(raw, 32768).to_int16() or 0)
}

// Reads an unsigned 16-bit little-endian integer from two bytes at `at`; missing
// bytes return an `Error` of kind `ERANGE`.
fn Bytes.uint16_le(at UInt) UInt16! {
	raw := msrt_bytes_read_word(self, at, 2, true)?
	return ok(raw.to_uint16() or 0)
}

// Reads a signed 16-bit big-endian integer from two bytes at `at`; missing bytes
// return an `Error` of kind `ERANGE`.
fn Bytes.int16_be(at UInt) Int16! {
	raw := msrt_bytes_read_word(self, at, 2, false)?
	return ok(signed(raw, 32768).to_int16() or 0)
}

// Reads an unsigned 16-bit big-endian integer from two bytes at `at`; missing bytes
// return an `Error` of kind `ERANGE`.
fn Bytes.uint16_be(at UInt) UInt16! {
	raw := msrt_bytes_read_word(self, at, 2, false)?
	return ok(raw.to_uint16() or 0)
}

// Reads a signed 32-bit little-endian integer from four bytes at `at`; missing
// bytes return an `Error` of kind `ERANGE`.
fn Bytes.int32_le(at UInt) Int32! {
	raw := msrt_bytes_read_word(self, at, 4, true)?
	return ok(signed(raw, 2147483648).to_int32() or 0)
}

// Reads an unsigned 32-bit little-endian integer from four bytes at `at`; missing
// bytes return an `Error` of kind `ERANGE`.
fn Bytes.uint32_le(at UInt) UInt32! {
	raw := msrt_bytes_read_word(self, at, 4, true)?
	return ok(raw.to_uint32() or 0)
}

// Reads a signed 32-bit big-endian integer from four bytes at `at`; missing bytes
// return an `Error` of kind `ERANGE`.
fn Bytes.int32_be(at UInt) Int32! {
	raw := msrt_bytes_read_word(self, at, 4, false)?
	return ok(signed(raw, 2147483648).to_int32() or 0)
}

// Reads an unsigned 32-bit big-endian integer from four bytes at `at`; missing
// bytes return an `Error` of kind `ERANGE`.
fn Bytes.uint32_be(at UInt) UInt32! {
	raw := msrt_bytes_read_word(self, at, 4, false)?
	return ok(raw.to_uint32() or 0)
}

// Reads a signed 64-bit little-endian integer from eight bytes at `at`; missing
// bytes return an `Error` of kind `ERANGE`.
fn Bytes.int64_le(at UInt) Int! {
	raw := msrt_bytes_read_word(self, at, 8, true)?
	return ok(raw)
}

// Reads a signed 64-bit big-endian integer from eight bytes at `at`; missing bytes
// return an `Error` of kind `ERANGE`.
fn Bytes.int64_be(at UInt) Int! {
	raw := msrt_bytes_read_word(self, at, 8, false)?
	return ok(raw)
}

// Reads an unsigned 64-bit little-endian integer from eight bytes at `at`,
// including the full UInt64 range. Negative offsets or missing bytes return an
// `Error` of kind `ERANGE`.
fn Bytes.uint64_le(at UInt) UInt64! {
	return read_uint64(self, at, true)
}

// Reads an unsigned 64-bit big-endian integer from eight bytes at `at`, including
// the full UInt64 range. Negative offsets or missing bytes return an `Error` of
// kind `ERANGE`.
fn Bytes.uint64_be(at UInt) UInt64! {
	return read_uint64(self, at, false)
}

/*
Reads an unsigned base-128 integer, least-significant group first, starting at byte offset `at`.
Reads at most ten bytes, and the tenth must be 0 or 1. Accepts nonminimal encodings and ignores trailing bytes.
An offset outside 0 <= at <= length() returns `ERANGE`; input that ends before the encoding does returns `EBADMSG`.
*/
fn Bytes.uvarint(at UInt) VarintRead[UInt64]! {
	if at > self.length() {
		return error(Error("invalid varint offset", kind: "ERANGE"))
	}

	remaining := self.length() - at
	var word = 0

	for i in 0..10 {
		if (i.to_uint64() or 0) >= remaining {
			return error(Error("incomplete varint", kind: "EBADMSG"))
		}

		byte := self.get(at + (i.to_uint64() or 0)).to_int()
		if i == 9 and byte > 1 {
			return error(Error("varint overflows 64 bits", kind: "ERANGE"))
		}

		word = word | ((byte & 127) << (i * 7))
		if byte < 128 {
			return ok(VarintRead(unsigned_word(word), at + (i.to_uint64() or 0) + 1))
		}
	}

	return error(Error("varint overflows 64 bits", kind: "ERANGE"))
}

// Reads a signed 64-bit zigzag integer: the encoded values 0, 1, 2, 3 decode to 0,
// -1, 1, -2. Offsets, the ten-byte bound, nonminimal encodings and errors are the
// same as for `uvarint`.
fn Bytes.varint(at UInt) VarintRead[Int]! {
	raw := self.uvarint(at)?
	half := (raw.value / 2).to_int() or 0
	if raw.value % 2 == 1 { return ok(VarintRead(-half - 1, raw.next_offset)) }

	return ok(VarintRead(half, raw.next_offset))
}

// Reads an IEEE 754 binary32 little-endian float from four bytes at `at`; missing
// bytes return an `Error` of kind `ERANGE`.
fn Bytes.float32_le(at UInt) Float32! {
	raw := msrt_bytes_read_word(self, at, 4, true)?
	return ok(msrt_float32_from_bits(raw).to_float32() or 0.0)
}

// Reads an IEEE 754 binary32 big-endian float from four bytes at `at`; missing
// bytes return an `Error` of kind `ERANGE`.
fn Bytes.float32_be(at UInt) Float32! {
	raw := msrt_bytes_read_word(self, at, 4, false)?
	return ok(msrt_float32_from_bits(raw).to_float32() or 0.0)
}

// Reads an IEEE 754 binary64 little-endian float from eight bytes at `at`; missing
// bytes return an `Error` of kind `ERANGE`.
fn Bytes.float64_le(at UInt) Float! {
	raw := msrt_bytes_read_word(self, at, 8, true)?
	return ok(msrt_float_from_bits(raw))
}

// Reads an IEEE 754 binary64 big-endian float from eight bytes at `at`; missing
// bytes return an `Error` of kind `ERANGE`.
fn Bytes.float64_be(at UInt) Float! {
	raw := msrt_bytes_read_word(self, at, 8, false)?
	return ok(msrt_float_from_bits(raw))
}

// Joins the parts end to end into one new Bytes; an empty list gives empty bytes.
// It allocates once and copies each part once, unlike repeated `concat`.
export fn join(parts List[Bytes]) Bytes {
	total := parts.map(part => part.length()).sum()
	var out = BytesBuilder()
	out.reserve(total)
	for part in parts {
		out.append_bytes(part)
	}
	return out.build()
}

// Builds a byte sequence efficiently before freezing it into an immutable value.
export extern type BytesBuilder

// Appends one byte to the end of the builder.
fn var BytesBuilder.append(value UInt8) Void { ... }

// Appends all supplied bytes in order; the input is unchanged.
fn var BytesBuilder.append_bytes(values Bytes) Void { ... }

// Appends every byte of `values` in order, like `List.extend`.
fn var BytesBuilder.extend(values List[UInt8]) Void {
	for value in values {
		self.append(value)
	}
}

// Consumes the builder and returns its bytes; the builder cannot be used
// afterwards.
fn move BytesBuilder.build() Bytes { ... }

// Returns the bytes appended so far and leaves the builder empty, for a builder
// held in a field.
fn var BytesBuilder.drain() Bytes { ... }

// Returns the bytes appended so far as text without copying them, or `null` when they
// are not valid UTF-8. The builder is empty afterwards either way, and keeps no buffer.
fn var BytesBuilder.drain_string() String? {
	return msrt_bytesbuilder_drain_string(self)
}

// Returns the number of bytes appended so far.
fn BytesBuilder.length() UInt { ... }

// Removes every appended byte and keeps the allocated capacity for reuse.
fn var BytesBuilder.clear() Void {
	msrt_bytesbuilder_clear(self)
}

// Makes room for `extra` more bytes, so appends up to that count do not reallocate. The
// bytes and length are unchanged; `extra` of zero does nothing.
fn var BytesBuilder.reserve(extra UInt) Void {
	msrt_bytesbuilder_reserve(self, extra)
}

// Borrows [start, end) of the appended bytes without copying.
// Bounds outside 0 <= start <= end <= length() fault. The builder
// cannot change while the view is used.
fn hold BytesBuilder.view(start, end UInt) &Bytes { ... }

// Returns the appended byte at `index`. An
// out-of-range index faults.
fn BytesBuilder.get(index UInt) UInt8 {
	return self.view(0, self.length())[index]
}

// Overwrites the appended byte at `index` in place, for patching a length prefix or
// header after the content is written. An
// out-of-range index faults.
fn var BytesBuilder.set(index UInt, value UInt8) Void {
	msrt_bytesbuilder_set(self, index, value.to_int())
}

// Appends one signed byte.
fn var BytesBuilder.append_int8(value Int8) Void {
	put_word(self, value.to_int(), 1, true)
}

// Appends a signed 16-bit little-endian integer.
fn var BytesBuilder.append_int16_le(value Int16) Void {
	put_word(self, value.to_int(), 2, true)
}

// Appends an unsigned 16-bit little-endian integer.
fn var BytesBuilder.append_uint16_le(value UInt16) Void {
	put_word(self, value.to_int(), 2, true)
}

// Appends a signed 16-bit big-endian integer.
fn var BytesBuilder.append_int16_be(value Int16) Void {
	put_word(self, value.to_int(), 2, false)
}

// Appends an unsigned 16-bit big-endian integer.
fn var BytesBuilder.append_uint16_be(value UInt16) Void {
	put_word(self, value.to_int(), 2, false)
}

// Appends a signed 32-bit little-endian integer.
fn var BytesBuilder.append_int32_le(value Int32) Void {
	put_word(self, value.to_int(), 4, true)
}

// Appends an unsigned 32-bit little-endian integer.
fn var BytesBuilder.append_uint32_le(value UInt32) Void {
	put_word(self, value.to_int(), 4, true)
}

// Appends a signed 32-bit big-endian integer.
fn var BytesBuilder.append_int32_be(value Int32) Void {
	put_word(self, value.to_int(), 4, false)
}

// Appends an unsigned 32-bit big-endian integer.
fn var BytesBuilder.append_uint32_be(value UInt32) Void {
	put_word(self, value.to_int(), 4, false)
}

// Appends a signed 64-bit little-endian integer.
fn var BytesBuilder.append_int64_le(value Int) Void {
	put_word(self, value, 8, true)
}

// Appends a signed 64-bit big-endian integer.
fn var BytesBuilder.append_int64_be(value Int) Void {
	put_word(self, value, 8, false)
}

// Appends an unsigned 64-bit little-endian integer, including the full UInt64
// range.
fn var BytesBuilder.append_uint64_le(value UInt64) Void {
	put_uint64(self, value, true)
}

// Appends an unsigned 64-bit big-endian integer, including the full UInt64 range.
fn var BytesBuilder.append_uint64_be(value UInt64) Void {
	put_uint64(self, value, false)
}

// Appends the shortest unsigned base-128 encoding, from one through ten bytes.
fn var BytesBuilder.append_uvarint(value UInt64) Void {
	var remaining = value

	while remaining >= 128 {
		self.append(((remaining % 128).to_uint8() or 0) + 128)
		remaining /= 128
	}

	self.append(remaining.to_uint8() or 0)
}

// Appends the shortest signed 64-bit zigzag encoding; even the most negative Int
// fits in ten bytes.
fn var BytesBuilder.append_varint(value Int) Void {
	if value < 0 {
		self.append_uvarint(((-(value + 1)).to_uint64() or 0) * 2 + 1)
		return
	}

	self.append_uvarint((value.to_uint64() or 0) * 2)
}

// Appends an IEEE 754 binary32 little-endian float.
fn var BytesBuilder.append_float32_le(value Float32) Void {
	put_word(self, msrt_float32_to_bits(value.to_float()), 4, true)
}

// Appends an IEEE 754 binary32 big-endian float.
fn var BytesBuilder.append_float32_be(value Float32) Void {
	put_word(self, msrt_float32_to_bits(value.to_float()), 4, false)
}

// Appends an IEEE 754 binary64 little-endian float.
fn var BytesBuilder.append_float64_le(value Float) Void {
	put_word(self, msrt_float_to_bits(value), 8, true)
}

// Appends an IEEE 754 binary64 big-endian float.
fn var BytesBuilder.append_float64_be(value Float) Void {
	put_word(self, msrt_float_to_bits(value), 8, false)
}

// A decoded variable-length integer and the absolute offset of the next byte.
// Example: `first := data.uvarint(0)?; second := data.varint(first.next_offset)?`.
export type VarintRead[T] {
	// The integer decoded as unsigned base-128 or signed zigzag by the read method.
	value T
	// The first byte after the encoding, relative to the receiver, including for a
	// slice.
	next_offset UInt
}

// Appends the low `width` bytes of `value` in the requested byte order.
fn put_word(var out BytesBuilder, value Int, width UInt, little Bool) Void {
	for i in 0..width {
		place := if little { i } else { width - 1 - i }
		out.append(((value >> ((8 * place).to_int() or 0)) & 255).to_uint8() or 0)
	}
}

// Reads a signed value from its unsigned bit pattern: `half` is 2 to the power
// `bits - 1`.
fn signed(raw, half Int) Int {
	if raw >= half { return raw - half * 2 }
	return raw
}

// Converts a 64-bit word without narrowing its unsigned upper half.
fn unsigned_word(raw Int) UInt64 {
	if raw >= 0 { return raw.to_uint64() or 0 }
	return ((raw + 9223372036854775807 + 1).to_uint64() or 0) + 9223372036854775808
}

// Reads the full word and preserves its unsigned upper half.
fn read_uint64(data Bytes, at UInt, little Bool) UInt64! {
	if data.length() < 8 or at > data.length() - 8 {
		return error(Error("out of range", kind: "ERANGE"))
	}
	return ok(unsigned_word(msrt_bytes_read_word(data, at, 8, little)?))
}

fn put_uint64(var out BytesBuilder, value UInt64, little Bool) Void {
	high := (value / 4294967296).to_int() or 0
	low := (value % 4294967296).to_int() or 0

	if little {
		put_word(out, low, 4, true)
		put_word(out, high, 4, true)
		return
	}

	put_word(out, high, 4, false)
	put_word(out, low, 4, false)
}

// Borrows `[start, end)` of `bytes`; a bound outside the bytes faults.
extern fn msrt_bytes_view(hold bytes Bytes, start, end UInt) &Bytes

// Borrows `[start, end)` of the appended bytes of `builder`; a bound outside them
// faults.
extern fn msrt_bytesbuilder_view(hold builder BytesBuilder, start, end UInt) &Bytes

// Appends one byte to `builder`.
extern fn msrt_bytesbuilder_append(var builder BytesBuilder, value UInt8) Void

// Appends the bytes of `values` to `builder`.
extern fn msrt_bytesbuilder_append_bytes(
	var builder BytesBuilder, hold values Bytes
) Void

// The appended bytes of `builder`, which is left empty.
extern fn msrt_bytesbuilder_build(var builder BytesBuilder) Bytes

// The appended bytes of `builder`, which is left empty; the same as
// `msrt_bytesbuilder_build`.
extern fn msrt_bytesbuilder_drain(var builder BytesBuilder) Bytes
