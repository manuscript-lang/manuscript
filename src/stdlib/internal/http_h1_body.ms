// Decoding of HTTP/1.1 message bodies: a fixed length, chunked transfer coding, or
// everything until the connection closes.

import (
	Bytes, BytesBuilder from "@std/bytes.ms",

	to_u8 from "@std/internal/c_int.ms",
	header_token_byte from "@std/internal/http_headers.ms",
)

export H1_BODY_NONE := 0
export H1_BODY_LENGTH := 1
export H1_BODY_CHUNKED := 2
export H1_BODY_UNTIL_CLOSE := 3
H1_DEC_SIZE := 0
H1_DEC_DATA := 1
H1_DEC_DATA_END := 2
H1_DEC_TRAILER := 3
export H1_DEC_DONE := 4
MAX_CHUNK_LINE UInt := 4096
MAX_TRAILER_BYTES UInt := 8192

export type H1BodyFeedResult {
	ok, progress Bool
	used UInt
	error_text String
}

// The result of feeding `used` bytes without a fault.
fn fed(progress Bool, used UInt) H1BodyFeedResult {
	return H1BodyFeedResult(ok: true, progress: progress, used: used, error_text: "")
}

// The result of a fault found after reading `used` bytes.
fn faulted(used UInt, text String) H1BodyFeedResult {
	return H1BodyFeedResult(
		ok: false, progress: true, used: used, error_text: text.clone()
	)
}

fn u8(hold b Bytes, i UInt) Int {
	return b[i].to_int()
}

fn hex_digit(b Int) Int {
	if b >= 48 and b <= 57 { return b - 48 }
	if b >= 65 and b <= 70 { return b - 55 }
	if b >= 97 and b <= 102 { return b - 87 }

	return -1
}

fn is_blank(b Int) Bool {
	return b == 32 or b == 9
}

// The size in a chunk-size line, ignoring extensions and blanks around the digits, or
// -1.
fn parse_chunk_size_slice(hold bv Bytes) Int {
	var end UInt = bv.index_of_byte(59, 0) or bv.length()
	var start UInt = 0
	while start < end and is_blank(u8(bv, start)) { start += 1 }
	while end > start and is_blank(u8(bv, end - 1)) { end -= 1 }
	if end == start or (end - start) > 16 { return -1 }

	var val = 0

	for i in start..end {
		d := hex_digit(u8(bv, i))
		if d < 0 { return -1 }

		val = (val * 16) + d
	}

	return val
}

fn has_bare_cr(hold bv Bytes) Bool {
	return bv.index_of_byte(13, 0) != null
}

// Whether a trailer line is `token: value` with a plain value.
fn valid_trailer_slice(hold bv Bytes) Bool {
	colon := bv.index_of_byte(58, 0) or 0
	if colon == 0 { return false }

	for i in 0..colon {
		if not header_token_byte(u8(bv, i)) { return false }
	}

	for i in (colon + 1)..bv.length() {
		b := u8(bv, i)
		if (b < 32 and b != 9) or b == 127 { return false }
	}

	return true
}

export type H1BodyDecoder {
	mode, state Int
	remaining, size_len, trailer_len UInt
	line BytesBuilder
}

// Clears the line being read.
fn var H1BodyDecoder.reset_line() Void {
	self.line.clear()
	self.size_len = 0
}

// Reads a byte of a chunk-size or trailer line other than its end; returns the fault,
// or empty.
fn var H1BodyDecoder.add_line_byte(b Int) String {
	if self.state == H1_DEC_SIZE {
		self.size_len += 1
		if self.size_len > MAX_CHUNK_LINE { return "chunk header too large" }
	} else {
		self.trailer_len += 1
		if self.trailer_len > MAX_TRAILER_BYTES { return "chunk trailers too large" }
	}

	self.line.append(to_u8(b))
	return ""
}

// Ends a chunk-size line of `clean_len` bytes (without CRLF); returns the fault, or
// empty.
fn var H1BodyDecoder.end_size_line(clean_len UInt) String {
	size := parse_chunk_size_slice(self.line.view(0, clean_len))
	self.reset_line()
	if size < 0 { return "invalid chunk size" }

	if size == 0 {
		self.state = H1_DEC_TRAILER
	} else {
		self.remaining = size.to_uint64() or 0
		self.state = H1_DEC_DATA
	}

	return ""
}

// Ends a trailer line of `clean_len` bytes; an empty one ends the body.
fn var H1BodyDecoder.end_trailer_line(clean_len UInt) String {
	if clean_len == 0 {
		self.line.clear()
		self.state = H1_DEC_DONE
		return ""
	}

	valid := valid_trailer_slice(self.line.view(0, clean_len))
	self.line.clear()
	return if valid { "" } else { "invalid chunk trailer" }
}

// Ends the line being read at its `\n`; returns the fault, or empty.
fn var H1BodyDecoder.end_line() String {
	size_state := self.state == H1_DEC_SIZE
	ll := self.line.length()

	if ll == 0 or self.line.get(ll - 1).to_int() != 13 {
		self.reset_line()
		return if size_state {
			"chunk size line must end with CRLF"
		} else {
			"trailer line must end with CRLF"
		}
	}

	clean_len := ll - 1

	if has_bare_cr(self.line.view(0, clean_len)) {
		self.reset_line()
		return if size_state { "bare CR in chunk size line" } else { "bare CR in trailer" }
	}

	if size_state { return self.end_size_line(clean_len) }

	return self.end_trailer_line(clean_len)
}

// Reads the byte after chunk data, which has to be CRLF; returns the fault, or empty.
fn var H1BodyDecoder.data_end_byte(b Int) String {
	if self.size_len == 0 {
		if b != 13 { return "invalid chunk ending" }

		self.size_len = 1
		return ""
	}

	if b != 10 { return "invalid chunk ending" }

	self.state = H1_DEC_SIZE
	self.size_len = 0
	return ""
}

// Reads one byte that is not chunk data; returns the fault, or empty.
fn var H1BodyDecoder.control_byte(b Int) String {
	if self.state == H1_DEC_DATA_END { return self.data_end_byte(b) }
	if b == 10 { return self.end_line() }

	return self.add_line_byte(b)
}

// Moves chunk data from `raw[used..]` to `out`; returns how many bytes it took.
fn var H1BodyDecoder.take_data(hold raw Bytes, used UInt, var out BytesBuilder) UInt {
	avail := raw.length() - used
	take := if avail < self.remaining { avail } else { self.remaining }

	if take > 0 {
		out.append_bytes(raw.view(used, used + take))
		self.remaining -= take
	}

	if self.remaining == 0 {
		self.state = H1_DEC_DATA_END
		self.size_len = 0
	}

	return take
}

// Feeds chunked input to the decoder.
fn var H1BodyDecoder.feed_chunked(
	hold raw Bytes, var out BytesBuilder
) H1BodyFeedResult {
	var used UInt = 0
	var progress = false

	while used < raw.length() and self.state != H1_DEC_DONE {
		if self.state == H1_DEC_DATA {
			take := self.take_data(raw, used, out)
			used += take
			if take > 0 { progress = true }
			continue
		}

		b := u8(raw, used)
		used += 1
		progress = true

		fault := self.control_byte(b)
		if not fault.is_empty() { return faulted(used, fault) }
	}

	return fed(progress, used)
}

export fn h1_body_new(mode Int, remaining UInt) H1BodyDecoder {
	return H1BodyDecoder(
		mode: mode,
		state: if mode == H1_BODY_CHUNKED { H1_DEC_SIZE } else { H1_DEC_DONE },
		remaining: remaining, size_len: 0, trailer_len: 0, line: BytesBuilder()
	)
}

export fn h1_body_is_done(hold dec H1BodyDecoder) Bool {
	if dec.mode == H1_BODY_NONE { return true }
	if dec.mode == H1_BODY_LENGTH { return dec.remaining == 0 }
	if dec.mode == H1_BODY_CHUNKED { return dec.state == H1_DEC_DONE }

	return false
}

export fn h1_body_feed(
	var dec H1BodyDecoder, hold raw Bytes, var out BytesBuilder
) H1BodyFeedResult {
	in_len := raw.length()
	if dec.mode == H1_BODY_NONE { return fed(false, 0) }

	if dec.mode == H1_BODY_UNTIL_CLOSE {
		if in_len > 0 { out.append_bytes(raw) }
		return fed(in_len > 0, in_len)
	}

	if dec.mode == H1_BODY_CHUNKED { return dec.feed_chunked(raw, out) }

	take := if in_len < dec.remaining { in_len } else { dec.remaining }

	if take > 0 {
		out.append_bytes(raw.view(0, take))
		dec.remaining -= take
	}

	return fed(take > 0, take)
}
