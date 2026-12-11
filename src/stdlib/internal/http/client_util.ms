// Shared pieces of the curl-backed HTTP client: its errors and the ASCII and
// header-token helpers.

import Bytes from "@std/bytes.ms"

export fn closed_error() Error {
	return Error("closed", kind: "EBADF")
}

export fn slice_bytes(data &Bytes, start, end UInt) Bytes {
	if sliced := data.slice(start, end) { return sliced }
	return Bytes([])
}
