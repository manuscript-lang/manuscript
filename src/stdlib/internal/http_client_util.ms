// Shared pieces of the curl-backed HTTP client: its errors and the ASCII and
// header-token helpers.

import Bytes from "@std/bytes.ms"

TOKEN_SPECIALS := "!#$%&'*+-.^_`|~"

export fn invalid_input() Error {
	return Error("invalid input", kind: "EINVAL")
}

export fn closed_error() Error {
	return Error("closed", kind: "EBADF")
}

export fn denied_error() Error {
	return Error("permission denied", kind: "EACCES")
}

export fn timed_out_error() Error {
	return Error("operation timed out", kind: "ETIMEDOUT")
}

export fn overflow_error() Error {
	return Error("limit exceeded", kind: "EOVERFLOW")
}

export fn bad_data_error() Error {
	return Error("invalid data", kind: "EBADMSG")
}

// Whether `b` is a byte of an RFC 9110 token, the characters of a method or a header
// name.
export fn is_token_byte(b Int) Bool {
	if b >= 48 and b <= 57 { return true }
	if b >= 65 and b <= 90 { return true }
	if b >= 97 and b <= 122 { return true }

	return TOKEN_SPECIALS.view_bytes().index_of_byte(b.to_uint8() or 0, 0) != null
}

export fn valid_header_name(name String) Bool {
	b := name.view_bytes()
	if b.is_empty() { return false }

	for i in 0..b.length() {
		if not is_token_byte(b.get(i).to_int()) { return false }
	}
	return true
}

export fn slice_bytes(data Bytes, start, end UInt) Bytes {
	if sliced := data.slice(start, end) { return sliced }
	return Bytes([])
}

fn lower_byte(b Int) Int {
	if b >= 65 and b <= 90 { return b + 32 }
	return b
}

export fn ascii_eq_fold(a, b Bytes) Bool {
	n := a.length()
	if n != b.length() { return false }

	for i in 0..n {
		if lower_byte(a.get(i).to_int()) != lower_byte(b.get(i).to_int()) {
			return false
		}
	}
	return true
}

export fn ascii_eq_fold_str(a Bytes, b String) Bool {
	return ascii_eq_fold(a, b.view_bytes())
}

export fn ascii_str_eq_fold(a, b String) Bool {
	return ascii_eq_fold(a.view_bytes(), b.view_bytes())
}

// The index of the first byte of `data` that is not optional whitespace (space or tab).
fn leading_ows_end(data Bytes) UInt {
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
fn trimmed_end(data Bytes, start UInt) UInt {
	var end = data.length()

	while end > start {
		b := data.get(end - 1).to_int()
		if b != 32 and b != 9 and b != 13 and b != 10 { break }

		end -= 1
	}

	return end
}

// `data` without the optional whitespace at its ends.
export fn trim_ows(data Bytes) Bytes {
	start := leading_ows_end(data)
	end := trimmed_end(data, start)
	if start == 0 and end == data.length() { return data.clone() }

	return slice_bytes(data, start, end)
}
