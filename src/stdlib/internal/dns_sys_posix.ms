// ms: allow_effect ffi

import (
	Bytes, BytesBuilder from "@std/bytes.ms",
	CInt, CSize, ConstPtr, Ptr, bytes_ptr from "@std/c.ms",

	msrt_bytes_from_ptr from "@std/internal/c_bytes.ms",
)

extern type CFile

extern fn malloc(size CSize) Ptr[Void]?

extern fn free(ptr Ptr[Void]?) Void

extern fn fopen(path, mode ConstPtr[UInt8]) Ptr[CFile]?

extern fn fread(ptr Ptr[Void], size, nmemb CSize, stream Ptr[CFile]) CSize

extern fn ferror(stream Ptr[CFile]) CInt

extern fn fclose(stream Ptr[CFile]) CInt

fn to_csize(v Int) CSize {
	return (if v > 0 { v } else { 0 }).to_uint64() or 0
}

type CFileGuard {
	file Ptr[CFile]?
}

fn move CFileGuard.close() Void! {
	f := self.file
	self.file = null
	if f != null { void fclose(f) }
}

type CMemGuard {
	raw Ptr[Void]?
}

fn move CMemGuard.close() Void! {
	p := self.raw
	self.raw = null
	if p != null { free(p) }
}

export fn dns_host_config_text() Bytes {
	guard := CFileGuard(
		file: fopen(
			bytes_ptr("/etc/resolv.conf\u{0000}".view_bytes()),
			bytes_ptr("rb\u{0000}".view_bytes()),
		)
	)
	stream := guard.file
	if stream == null { return Bytes([]) }

	mem := CMemGuard(raw: malloc(to_csize(4096)))
	raw := mem.raw
	if raw == null { return Bytes([]) }

	u8 Ptr[UInt8] := raw
	var out = BytesBuilder()

	while true {
		got UInt := fread(raw, to_csize(1), to_csize(4096), stream).to_int() or 0
		if got > 0 {
			out.append_bytes(msrt_bytes_from_ptr(u8.as_const(), got))
		}
		if got < 4096 { break }
	}

	if ferror(stream).to_int() != 0 { return Bytes([]) }

	return out.build()
}
