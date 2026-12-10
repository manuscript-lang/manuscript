// ms: allow_effect ffi

import (
	Bytes, BytesBuilder from "@std/bytes.ms",
	CMemory, c_memory from "@std/c.ms",
)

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
