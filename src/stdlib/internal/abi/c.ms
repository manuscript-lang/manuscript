// ms: allow_effect ffi

import (
	Bytes, BytesBuilder from "@std/bytes.ms",
	CInt, CSize, ConstPtr, Ptr from "@std/c.ms",
)

// Copies `len` bytes starting at `src` into a fresh `Bytes` value.
// ms: effect ffi
export extern fn msrt_bytes_from_ptr[T](src ConstPtr[T], len UInt) Bytes

// ms: allow MSL143 a fresh block has no C type until the caller names one
export extern fn ms_alloc(size CSize) Ptr[Void]

// ms: allow MSL143 a fresh block has no C type until the caller names one
export extern fn ms_alloc_zeroed(size CSize) Ptr[Void]

// Frees a block from `ms_alloc` or `ms_alloc_zeroed`; null is allowed.
// ms: allow MSL143 a block of any C type is freed the same way
export extern fn ms_free(ptr Ptr[Void]?) Void

// ms: allow MSL143 memcpy copies memory of any C type
export extern fn memcpy(dst Ptr[Void], src ConstPtr[Void], n CSize) Ptr[Void]?

// ms: allow MSL143 memmove copies overlapping memory of any C type
export extern fn memmove(dst Ptr[Void], src ConstPtr[Void], n CSize) Ptr[Void]?

// ms: allow MSL143 memset fills memory of any C type
export extern fn memset(dst Ptr[Void], c CInt, n CSize) Ptr[Void]?

// ms: allow MSL143 memcmp compares memory of any C type
export extern fn memcmp(a, b ConstPtr[Void], n CSize) CInt

// The failure text of a native that returns `T!` (abi/err_text.h): the C side fills a
// plain `MsErr`, and `ms_err_take` hands its buffer to Manuscript as `Bytes` without
// copying.
export extern type NativeErr

// ms: effect ffi
extern fn ms_err_take(err Ptr[NativeErr]) Bytes

// ms: allow_effect ffi
export fn err_said(err Ptr[NativeErr]) String {
	return bytes_to_text(ms_err_take(err))
}

// Decodes UTF-8 bytes from C, replacing non-ASCII bytes with `?` when invalid.
fn bytes_to_text(raw &Bytes) String {
	if raw.is_empty() { return "" }
	return raw.decode_utf8() or ascii_only(raw)
}

fn ascii_only(raw &Bytes) String {
	var out = BytesBuilder()
	out.reserve(raw.length())

	for i in 0..raw.length() {
		b := raw[i]
		out.append(if b < 128 { b } else { 63 })
	}

	return out.build().decode_utf8() or ""
}

// A count returned by a C call as a signed int: a negative value (failure) reads as 0.
export fn count_of(value Int) UInt {
	return value.to_uint64() or 0
}

export fn to_u8(value Int) UInt8 {
	return value.to_uint8_wrapping()
}
