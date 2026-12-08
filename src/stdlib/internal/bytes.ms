import (
	Bytes, BytesBuilder from "@std/bytes.ms",
	CInt, ConstPtr from "@std/c.ms",
)

/*
Fixed-width number codecs for Bytes and BytesBuilder, written in Manuscript over one word reader and four float bit casts.
They apply wherever Bytes and BytesBuilder are used, without an import.
The `width` bytes at `at` (1, 2, 4 or 8) as an unsigned number; eight bytes keep their bit pattern as an Int.
*/
export extern fn msrt_bytes_read_word(data Bytes, at, width Int, little Bool) Int!

export extern fn msrt_float_from_bits(bits Int) Float

export extern fn msrt_float_to_bits(value Float) Int

export extern fn msrt_float32_from_bits(bits Int) Float

export extern fn msrt_float32_to_bits(value Float) Int

export extern fn msrt_bytes_join(parts List[Bytes]) Bytes

// The C library's byte comparison: zero when the first `count` bytes of both are equal.
export extern fn memcmp(left, right ConstPtr[UInt8], count Int) CInt

// The first offset of `needle` in `hay`, or -1; an empty needle matches at 0.
export extern fn msrt_bytes_find(hay, needle Bytes) Int

// The last offset of `needle` in `hay`, or -1; an empty needle matches at the length.
export extern fn msrt_bytes_rfind(hay, needle Bytes) Int

// The bytes with the one at `index` replaced; `index` is checked by the caller.
export extern fn msrt_bytes_with_value(hold bytes Bytes, index, value Int) Bytes

// The bytes of `bytes` followed by those of `other`, as a new value.
export extern fn msrt_bytes_concat(hold bytes, other Bytes) Bytes

// Every part of `bytes` between occurrences of `separator`.
export extern fn msrt_bytes_split(hold bytes, separator Bytes) List[Bytes]

// One UInt8 per byte.
export extern fn msrt_bytes_copy(hold bytes Bytes) List[UInt8]

// The offset of the first byte equal to `value` at or after `start`, or none.
export extern fn msrt_bytes_index_of_byte(hold bytes Bytes, value, start Int) Int?

// The bytes as text, or none when they are not valid UTF-8.
export extern fn msrt_bytes_decode_utf8(hold bytes Bytes) String?

// The bytes in `[start, end)` as text, or none when the range or the bytes are invalid.
export extern fn msrt_bytes_decode_utf8_range(hold bytes Bytes, start, end Int) String?

// The bytes in `[start, end)` as a new value; bounds outside the length are an `ERANGE`
// error.
export extern fn msrt_bytes_slice(hold bytes Bytes, start, end Int) Bytes!

// Empties the builder and keeps its buffer.
export extern fn msrt_bytesbuilder_clear(var builder BytesBuilder) Void

// Makes room for `extra` more bytes; zero or below does nothing.
export extern fn msrt_bytesbuilder_reserve(var builder BytesBuilder, extra Int) Void

// Overwrites the appended byte at `index`; an index or value out of range faults.
export extern fn msrt_bytesbuilder_set(var builder BytesBuilder, index, value Int) Void

// Borrows `[start, end)` of `bytes`; a bound outside the bytes faults.
export extern fn msrt_bytes_view(hold bytes Bytes, start, end Int) &Bytes

// Borrows `[start, end)` of the appended bytes of `builder`; a bound outside them faults.
export extern fn msrt_bytesbuilder_view(hold builder BytesBuilder, start, end Int) &Bytes

// Appends one byte to `builder`.
export extern fn msrt_bytesbuilder_append(var builder BytesBuilder, value UInt8) Void

// Appends the bytes of `values` to `builder`.
export extern fn msrt_bytesbuilder_append_bytes(var builder BytesBuilder, hold values Bytes) Void

// The appended bytes of `builder`, which is left empty.
export extern fn msrt_bytesbuilder_build(var builder BytesBuilder) Bytes

// The appended bytes of `builder`, which is left empty; the same as `msrt_bytesbuilder_build`.
export extern fn msrt_bytesbuilder_drain(var builder BytesBuilder) Bytes

// The bytes as text without a copy, or none when they are not valid UTF-8. The bytes are
// consumed either way.
export extern fn msrt_bytes_decode_utf8_take(var bytes Bytes) String?

// The appended bytes of `builder` as text without a copy, or none when they are not valid
// UTF-8. The builder is left empty either way.
export extern fn msrt_bytesbuilder_drain_string(var builder BytesBuilder) String?
