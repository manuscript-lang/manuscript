// ms: allow_effect ffi

import (
	Bytes, BytesBuilder from "@std/bytes.ms",
	CMemory, Ptr, c_memory from "@std/c.ms",
)

// The failure text of a native that returns `T!` (abi/err_text.h): the C side fills a
// plain `MsErr`, and Manuscript copies its bytes into an exactly sized buffer, builds
// the
// `String` and frees the C text.
// The `MsErr` slot a native fills with its failure text.
export extern type NativeErr

// ms: effect ffi
extern fn ms_err_len(err Ptr[NativeErr]) UInt

// ms: effect ffi
extern fn ms_err_take(err Ptr[NativeErr], dst Ptr[UInt8]) Void

// ms: allow_effect ffi
export fn err_said(err Ptr[NativeErr]) String {
	len := ms_err_len(err)
	if len == 0 { return "" }

	buf := c_memory[UInt8](len).get()
	void ms_err_take(err, buf.pointer())

	raw := buf.to_bytes()
	return raw.decode_utf8() or ascii_only(raw)
}

// Builds a `String` from a plain C ABI function that writes text into a buffer. `fill`
// calls the C function with the buffer and returns the text length, which is more than
// the buffer's length when the text did not fit; it is then called again with a buffer
// that is large enough. C fills bytes, Manuscript builds the `String`.
export fn text_from_c(fill fn(&CMemory[UInt8]) UInt) String {
	raw := bytes_from_c(fill)
	return raw.decode_utf8() or ascii_only(raw)
}

// Like `text_from_c`, for bytes that are not text.
export fn bytes_from_c(fill fn(&CMemory[UInt8]) UInt) Bytes {
	var buf = c_memory[UInt8](64).get()
	len := fill(buf)

	if len > buf.length() {
		buf = c_memory[UInt8](len).get()
		void fill(buf)
	}

	if out := buf.to_bytes().slice(0, len) { return out }

	return Bytes()
}

// The text with every byte above 127 replaced by `?`, for C text that is not UTF-8 (a
// Unix socket path may hold any byte).
fn ascii_only(raw &Bytes) String {
	var out = BytesBuilder()
	var i UInt = 0

	while i < raw.length() {
		b := raw.get(i)
		out.append(if b < 128 { b } else { 63 })
		i += 1
	}

	return out.build().decode_utf8() or ""
}
