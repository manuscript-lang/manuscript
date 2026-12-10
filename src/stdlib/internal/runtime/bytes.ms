import (
	Bytes, BytesBuilder from "@std/bytes.ms",
	CInt, ConstPtr from "@std/c.ms",
)

/*
Fixed-width number codecs for Bytes and BytesBuilder, written in Manuscript over one word reader and four float bit casts.
They apply wherever Bytes and BytesBuilder are used, without an import.
The `width` bytes at `at` (1, 2, 4 or 8) as an unsigned number; eight bytes keep their bit pattern as an Int.
*/
export extern fn msrt_bytes_read_word(data Bytes, at UInt, width Int, little Bool) Int!

export extern fn msrt_float_from_bits(bits Int) Float

export extern fn msrt_float_to_bits(value Float) Int

export extern fn msrt_float32_from_bits(bits Int) Float

export extern fn msrt_float32_to_bits(value Float) Int

// The C library's byte comparison: zero when the first `count` bytes of both are equal.
export extern fn memcmp(left, right ConstPtr[UInt8], count UInt) CInt

// The first offset of `needle` in `hay` at or after `start`, or -1; an empty needle
// matches at `start`, and a `start` past the end finds nothing. `rare` is -1 or the
// result of `msrt_bytes_rare(needle)`, which a loop that searches again and again for
// one needle computes once.
export extern fn msrt_bytes_find_from(hay, needle Bytes, start, rare Int) Int

// The index of the needle's rarest byte, which speeds up long searches, or -1 for a
// needle shorter than two bytes.
export extern fn msrt_bytes_rare(needle Bytes) Int

// The last offset of `needle` in `hay`, or -1; an empty needle matches at the length.
export extern fn msrt_bytes_rfind(hay, needle Bytes) Int

// The bytes of `bytes` followed by those of `other`, as a new value.
export extern fn msrt_bytes_concat(hold bytes, other Bytes) Bytes

// One UInt8 per byte.
export extern fn msrt_bytes_copy(hold bytes Bytes) List[UInt8]

// The offset of the first byte equal to `value` at or after `start`, or none.
export extern fn msrt_bytes_index_of_byte(hold bytes Bytes, value Int, start UInt) UInt?

// The bytes as text, or none when they are not valid UTF-8.
export extern fn msrt_bytes_decode_utf8(hold bytes Bytes) String?

// Empties the builder and keeps its buffer.
export extern fn msrt_bytesbuilder_clear(var builder &BytesBuilder) Void

// Makes room for `extra` more bytes; zero does nothing.
export extern fn msrt_bytesbuilder_reserve(var builder &BytesBuilder, extra UInt) Void

// Overwrites the appended byte at `index`; an index or value out of range faults.
export extern fn msrt_bytesbuilder_set(
	var builder &BytesBuilder, index UInt, value Int
) Void

// The bytes as text without a copy, or none when they are not valid UTF-8. The bytes
// are consumed either way.
export extern fn msrt_bytes_decode_utf8_take(var bytes &Bytes) String?
