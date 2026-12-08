import (
	Bytes from "@std/bytes.ms",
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

export extern fn msrt_bits_bit_and(left, right Int) Int

export extern fn msrt_bits_shift_right(value, count Int) Int

export extern fn msrt_bytes_join(parts List[Bytes]) Bytes

// The C library's byte comparison: zero when the first `count` bytes of both are equal.
export extern fn memcmp(left, right ConstPtr[UInt8], count Int) CInt
