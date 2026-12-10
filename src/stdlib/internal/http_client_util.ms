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

// The index of the first byte of `data` that is not optional whitespace (space or tab).
fn leading_ows_end(data &Bytes) UInt {
	var start UInt = 0

	while start < data.length() {
		b := data.get(start).to_int()
		if b != 32 and b != 9 { break }

		start += 1
	}

	return start
}

// The index after the last byte of `data` past `start` that is not whitespace (space,
// tab, CR or LF).
fn trimmed_end(data &Bytes, start UInt) UInt {
	var end = data.length()

	while end > start {
		b := data.get(end - 1).to_int()
		if b != 32 and b != 9 and b != 13 and b != 10 { break }

		end -= 1
	}

	return end
}

// `data` without the optional whitespace at its ends.
export fn trim_ows(data &Bytes) Bytes {
	start := leading_ows_end(data)
	end := trimmed_end(data, start)
	if start == 0 and end == data.length() { return data.clone() }

	return slice_bytes(data, start, end)
}
