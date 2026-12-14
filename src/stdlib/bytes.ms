// ms: allow_effect ffi

import (
	ConstPtr, bytes_ptr from "@std/c.ms",

	msrt_bytes_concat, msrt_bytes_copy, msrt_bytes_find_from, msrt_bytes_hash,
	msrt_bytes_index_of_byte, msrt_bytes_rare, msrt_bytes_rfind, msrt_float32_from_bits,
	msrt_float32_to_bits, msrt_float_from_bits, msrt_float_to_bits,
	msrt_post_fault from "@std/internal/abi/runtime.ms",
	memcmp from "@std/internal/c/memory.ms",
	Buf, buf_empty from "@std/internal/runtime/buf.ms",
	out_of_range from "@std/internal/runtime/errors.ms",
)

// An immutable sequence of bytes, such as `"hello".to_bytes()`. Use `decode_utf8()` to
// read text; invalid UTF-8 returns `null`. Indices and slice bounds count bytes from
// zero.
export opaque type Bytes {
	// Opaque 24-byte backing buffer; use `Bytes` methods rather than accessing
	// directly.
	buf Buf[UInt8] = buf_empty[UInt8]()
}

// Returns the byte at `key`. Faults when `key` is out of range.
fn hold Bytes.at(key UInt) &UInt8 {
	return self.buf.at(key)
}

// Reports whether both byte sequences hold the same bytes.
fn Bytes.equals(other &Bytes) Bool {
	if self.length() != other.length() { return false }
	if self.length() == 0 { return true }

	return memcmp(bytes_ptr(self), bytes_ptr(other), self.length()) == 0
}

// Returns a hash code for the bytes.
fn Bytes.hash() Int {
	return msrt_bytes_hash(self)
}

// Borrows all of the bytes without copying, like `String.view_bytes`.
fn hold Bytes.view_bytes() &Bytes {
	return self.view(0, self.length())
}

// Copies byte storage without changing the receiver.
fn Bytes.clone() Bytes {
	return Bytes(buf: self.buf.clone_bytes())
}

// Tests whether `value` occurs as a byte subsequence.
fn Bytes.contains(value &Bytes) Bool {
	return msrt_bytes_find_from(self, value, 0, -1) >= 0
}

/*
Splits at every occurrence of `separator` and returns the parts as a new list.
Empty parts are kept, so empty data with a nonempty separator yields one empty Bytes.
An empty separator yields one Bytes per byte, and no parts for empty data.
*/
fn Bytes.split(separator &Bytes) List[Bytes] {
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
	rare := if sep_len > 1 { msrt_bytes_rare(separator) } else { -1 }

	while start <= n {
		var found UInt? = null

		if sep_len == 1 {
			found = msrt_bytes_index_of_byte(self, separator[0].to_int(), start)
		} else {
			found = msrt_bytes_find_from(self, separator, start.to_int() or 0, rare).to_uint64()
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
fn hold Bytes.view(start, end UInt) &Bytes {
	if start > end or end > self.buf.length() {
		msrt_post_fault(
			6,
			f"BytesBuilder.view: bounds {start}..{end} are outside a length of {self.buf.length()}",
		)
		return Bytes()
	}

	return Bytes(buf: self.buf.view_range(start, end))
}

// Returns an unsigned byte. An
// out-of-range index raises a fault.
fn Bytes.get(index UInt) UInt8 {
	return self[index]
}

// Reads the `N` bytes from `index` as one `Simd[UInt8, N]`; `N` comes from the type the
// result is given, as in `lanes Simd[UInt8, 16] := data.load(at)`. Bytes `index` to
// `index + N - 1` must all lie in the bytes; otherwise it faults.
fn Bytes.load[N](index UInt) Simd[UInt8, N] { ... }

// Returns an unsigned byte, or `default` when the index is out of range.
fn Bytes.get_or(index UInt, default UInt8) UInt8 {
	if index < self.length() {
		return self[index]
	}
	return default
}

// Returns the first matching byte offset or `null`; empty `value` matches at zero.
fn Bytes.index_of(value &Bytes) UInt? {
	return msrt_bytes_find_from(self, value, 0, -1).to_uint64()
}

// Returns the first offset at or after `start` holding the byte `value`, or `null`.
// A `start` past length() gives `null`.
fn Bytes.index_of_byte(value UInt8, start UInt = 0) UInt? {
	return msrt_bytes_index_of_byte(self, value.to_int(), start)
}

// Returns the last matching byte offset or `null`; empty `value` matches at
// length().
fn Bytes.last_index_of(value &Bytes) UInt? {
	return msrt_bytes_rfind(self, value).to_uint64()
}

// Tests whether the receiver begins with these bytes.
// ms: allow_effect ffi
fn Bytes.starts_with(prefix &Bytes) Bool {
	n := prefix.length()
	if n == 0 { return true }

	return n <= self.length() and memcmp(bytes_ptr(self), bytes_ptr(prefix), n) == 0
}

// Tests whether the receiver ends with these bytes.
// ms: allow_effect ffi
fn Bytes.ends_with(suffix &Bytes) Bool {
	n := suffix.length()
	if n == 0 { return true }

	return (
		n <= self.length()
		and memcmp(
			bytes_ptr(self.view(self.length() - n, self.length())), bytes_ptr(suffix), n
		) == 0
	)
}

// The first byte's address, valid while the receiver is alive and unchanged.
fn Bytes.data() ConstPtr[UInt8] {
	return self.buf.data_ptr()
}

// Returns a reversed copy without changing the receiver.
fn Bytes.reversed() Bytes {
	n := self.length()
	var out = BytesBuilder()
	out.reserve(n)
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
	out.set(index, value)
	return out.build()
}

// Tests whether the receiver contains no bytes.
fn Bytes.is_empty() Bool {
	return self.buf.is_empty()
}

// Returns a fresh mutable list of unsigned byte values; changing it leaves the
// Bytes unchanged.
fn Bytes.values() List[UInt8] {
	return msrt_bytes_copy(self)
}

// Returns concatenated bytes without changing either operand.
fn Bytes.concat(other &Bytes) Bytes {
	return msrt_bytes_concat(self, other)
}

// Returns the number of bytes, not the number of Unicode characters.
fn Bytes.length() UInt {
	return self.buf.length()
}

// Decodes valid UTF-8 as text, or returns `null` when the bytes are invalid. Bytes
// that die at the call move into the text without a copy.
fn Bytes.decode_utf8() String? { ... }

// Reads one signed byte at `at`; a missing byte returns an `Error` of kind
// `ERANGE`.
fn Bytes.int8(at UInt) Int8! {
	if at >= self.length() { return error(out_of_range()) }
	return ok(self[at].to_int().to_int8_wrapping())
}

// Reads one unsigned byte at `at`; a missing byte returns an `Error` of kind
// `ERANGE`.
fn Bytes.uint8(at UInt) UInt8! {
	if at >= self.length() { return error(out_of_range()) }
	return ok(self[at])
}

// Reads a signed 16-bit little-endian integer from two bytes at `at`; missing bytes
// return an `Error` of kind `ERANGE`.
fn Bytes.int16_le(at UInt) Int16! {
	return ok(read_word(self, at, 2, true)?.to_int16_wrapping())
}

// Reads an unsigned 16-bit little-endian integer from two bytes at `at`; missing
// bytes return an `Error` of kind `ERANGE`.
fn Bytes.uint16_le(at UInt) UInt16! {
	return ok(read_word(self, at, 2, true)?.to_uint16_wrapping())
}

// Reads a signed 16-bit big-endian integer from two bytes at `at`; missing bytes
// return an `Error` of kind `ERANGE`.
fn Bytes.int16_be(at UInt) Int16! {
	return ok(read_word(self, at, 2, false)?.to_int16_wrapping())
}

// Reads an unsigned 16-bit big-endian integer from two bytes at `at`; missing bytes
// return an `Error` of kind `ERANGE`.
fn Bytes.uint16_be(at UInt) UInt16! {
	return ok(read_word(self, at, 2, false)?.to_uint16_wrapping())
}

// Reads a signed 32-bit little-endian integer from four bytes at `at`; missing
// bytes return an `Error` of kind `ERANGE`.
fn Bytes.int32_le(at UInt) Int32! {
	return ok(read_word(self, at, 4, true)?.to_int32_wrapping())
}

// Reads an unsigned 32-bit little-endian integer from four bytes at `at`; missing
// bytes return an `Error` of kind `ERANGE`.
fn Bytes.uint32_le(at UInt) UInt32! {
	return ok(read_word(self, at, 4, true)?.to_uint32_wrapping())
}

// Reads a signed 32-bit big-endian integer from four bytes at `at`; missing bytes
// return an `Error` of kind `ERANGE`.
fn Bytes.int32_be(at UInt) Int32! {
	return ok(read_word(self, at, 4, false)?.to_int32_wrapping())
}

// Reads an unsigned 32-bit big-endian integer from four bytes at `at`; missing
// bytes return an `Error` of kind `ERANGE`.
fn Bytes.uint32_be(at UInt) UInt32! {
	return ok(read_word(self, at, 4, false)?.to_uint32_wrapping())
}

// Reads a signed 64-bit little-endian integer from eight bytes at `at`; missing
// bytes return an `Error` of kind `ERANGE`.
fn Bytes.int64_le(at UInt) Int! {
	return read_word(self, at, 8, true)
}

// Reads a signed 64-bit big-endian integer from eight bytes at `at`; missing bytes
// return an `Error` of kind `ERANGE`.
fn Bytes.int64_be(at UInt) Int! {
	return read_word(self, at, 8, false)
}

// Reads an unsigned 64-bit little-endian integer from eight bytes at `at`,
// including the full UInt64 range. Missing bytes return an `Error` of kind `ERANGE`.
fn Bytes.uint64_le(at UInt) UInt64! {
	return read_uint64(self, at, true)
}

// Reads an unsigned 64-bit big-endian integer from eight bytes at `at`, including
// the full UInt64 range. Missing bytes return an `Error` of kind `ERANGE`.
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
		if i.to_uint64_wrapping() >= remaining {
			return error(Error("incomplete varint", kind: "EBADMSG"))
		}

		byte := self.get(at + i.to_uint64_wrapping()).to_int()
		if i == 9 and byte > 1 {
			return error(Error("varint overflows 64 bits", kind: "ERANGE"))
		}

		word = word | ((byte & 127) << (i * 7))
		if byte < 128 {
			return ok(
				VarintRead(
					word.to_uint64_wrapping(), at + i.to_uint64_wrapping() + 1
				)
			)
		}
	}

	return error(Error("varint overflows 64 bits", kind: "ERANGE"))
}

// Reads a signed 64-bit zigzag integer: the encoded values 0, 1, 2, 3 decode to 0,
// -1, 1, -2. Offsets, the ten-byte bound, nonminimal encodings and errors are the
// same as for `uvarint`.
fn Bytes.varint(at UInt) VarintRead[Int]! {
	raw := self.uvarint(at)?
	half := (raw.value / 2).to_int_wrapping()
	if raw.value % 2 == 1 { return ok(VarintRead(-half - 1, raw.next_offset)) }

	return ok(VarintRead(half, raw.next_offset))
}

// Reads an IEEE 754 binary32 little-endian float from four bytes at `at`; missing
// bytes return an `Error` of kind `ERANGE`.
fn Bytes.float32_le(at UInt) Float32! {
	raw := read_word(self, at, 4, true)?
	return ok(msrt_float32_from_bits(raw).to_float32() or 0.0)
}

// Reads an IEEE 754 binary32 big-endian float from four bytes at `at`; missing
// bytes return an `Error` of kind `ERANGE`.
fn Bytes.float32_be(at UInt) Float32! {
	raw := read_word(self, at, 4, false)?
	return ok(msrt_float32_from_bits(raw).to_float32() or 0.0)
}

// Reads an IEEE 754 binary64 little-endian float from eight bytes at `at`; missing
// bytes return an `Error` of kind `ERANGE`.
fn Bytes.float64_le(at UInt) Float! {
	raw := read_word(self, at, 8, true)?
	return ok(msrt_float_from_bits(raw))
}

// Reads an IEEE 754 binary64 big-endian float from eight bytes at `at`; missing
// bytes return an `Error` of kind `ERANGE`.
fn Bytes.float64_be(at UInt) Float! {
	raw := read_word(self, at, 8, false)?
	return ok(msrt_float_from_bits(raw))
}

// Joins the parts end to end into one new Bytes; an empty list gives empty bytes.
// It allocates once and copies each part once, unlike repeated `concat`.
export fn join(parts &List[Bytes]) Bytes {
	total := parts.map(part => part.length()).sum()
	var out = BytesBuilder()
	out.reserve(total)
	for part in parts {
		out.append_bytes(part)
	}
	return out.build()
}

// Builds a byte sequence efficiently before freezing it into an immutable value.
export type BytesBuilder {
	// Opaque 24-byte backing buffer; use the builder methods rather than accessing
	// directly.
	buf Buf[UInt8] = buf_empty[UInt8]()
}

// Appends one byte to the end of the builder.
fn var BytesBuilder.append(value UInt8) Void {
	self.buf.push(value, min_cap: 32)
}

// Appends all supplied bytes in order; the input is unchanged.
fn var BytesBuilder.append_bytes(values &Bytes) Void {
	self.buf.append_bytes_buf(values.buf)
}

// Appends every byte of `values` in order, like `List.extend`.
fn var BytesBuilder.extend(values &List[UInt8]) Void {
	self.reserve(values.length())
	for value in values {
		self.append(value)
	}
}

// Consumes the builder and returns its bytes; the builder cannot be used
// afterwards.
fn move BytesBuilder.build() Bytes {
	var b = self
	return b.drain()
}

// Returns the bytes appended so far and leaves the builder empty, for a builder
// held in a field.
fn var BytesBuilder.drain() Bytes {
	return Bytes(buf: self.buf.take_buf())
}

// Returns the number of bytes appended so far.
fn BytesBuilder.length() UInt {
	return self.buf.length()
}

// Removes every appended byte and keeps the allocated capacity for reuse.
fn var BytesBuilder.clear() Void {
	self.buf.clear_plain()
}

// Makes room for `extra` more bytes, so appends up to that count do not reallocate. The
// bytes and length are unchanged; `extra` of zero does nothing.
fn var BytesBuilder.reserve(extra UInt) Void {
	self.buf.reserve(extra, min_cap: 32)
}

// Borrows [start, end) of the appended bytes without copying.
// Bounds outside 0 <= start <= end <= length() fault. The builder
// cannot change while the view is used.
fn hold BytesBuilder.view(start, end UInt) &Bytes {
	if start > end or end > self.buf.length() {
		msrt_post_fault(
			6,
			f"BytesBuilder.view: bounds {start}..{end} are outside a length of {self.buf.length()}",
		)
		return Bytes()
	}

	return Bytes(buf: self.buf.view_range(start, end))
}

// Returns the appended byte at `index`. An
// out-of-range index faults.
fn BytesBuilder.get(index UInt) UInt8 {
	return self.buf.at(index)
}

// Overwrites the appended byte at `index` in place, for patching a length prefix or
// header after the content is written. An
// out-of-range index faults.
fn var BytesBuilder.set(index UInt, value UInt8) Void {
	n := self.buf.length()

	if index >= n {
		if n == 0 {
			msrt_post_fault(
				6,
				f"BytesBuilder.set: index has no valid value for an empty collection, found {index}",
			)
		} else {
			msrt_post_fault(
				6,
				f"BytesBuilder.set: index must be between 0 and {n - 1}, found {index}"
			)
		}

		return
	}

	self.buf.set_at(index, value)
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
		self.append((remaining % 128).to_uint8_wrapping() + 128)
		remaining /= 128
	}

	self.append(remaining.to_uint8_wrapping())
}

// Appends the shortest signed 64-bit zigzag encoding; even the most negative Int
// fits in ten bytes.
fn var BytesBuilder.append_varint(value Int) Void {
	if value < 0 {
		self.append_uvarint((-(value + 1)).to_uint64_wrapping() * 2 + 1)
		return
	}

	self.append_uvarint(value.to_uint64_wrapping() * 2)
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
fn put_word(var out &BytesBuilder, value Int, width UInt, little Bool) Void {
	for i in 0..width {
		place := if little { i } else { width - 1 - i }
		out.append(((value >> (8 * place).to_int_wrapping()) & 255).to_uint8_wrapping())
	}
}

// Reads `width` bytes (2, 4, or 8) at `at` in little- or big-endian byte order.
fn read_word(data &Bytes, at, width UInt, little Bool) Int! {
	n := data.length()
	if n < width or at > n - width {
		return error(out_of_range())
	}

	var out = 0

	if little {
		var shift = 0

		for i in 0..width {
			out = out | (data[at + i].to_int() << shift)
			shift += 8
		}
	} else {
		for i in 0..width {
			out = (out << 8) | data[at + i].to_int()
		}
	}

	return ok(out)
}

fn read_uint64(data &Bytes, at UInt, little Bool) UInt64! {
	if data.length() < 8 or at > data.length() - 8 {
		return error(Error("out of range", kind: "ERANGE"))
	}
	return ok(read_word(data, at, 8, little)?.to_uint64_wrapping())
}

fn put_uint64(var out &BytesBuilder, value UInt64, little Bool) Void {
	put_word(out, value.to_int_wrapping(), 8, little)
}
