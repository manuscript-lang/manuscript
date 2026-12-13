import (
	Bytes, BytesBuilder from "@std/bytes.ms",

	to_u8 from "@std/internal/c/int.ms",
	head_first_line, head_line, header_eq_ci_range, header_valid_name_range,
	header_valid_value_range, skip_blanks,
	trim_blanks_end from "@std/internal/http/headers.ms",
	decimal_value, hex_value from "@std/internal/text/ascii.ms",
)

// Decoding of HTTP/1.1 message bodies: a fixed length, chunked transfer coding, or
// everything until the connection closes.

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

type H1BodyFeedResult {
	ok, progress Bool
	used UInt
}

// The result of feeding `used` bytes without a fault.
fn fed(progress Bool, used UInt) H1BodyFeedResult {
	return H1BodyFeedResult(ok: true, progress: progress, used: used)
}

// The result of a fault found after reading `used` bytes.
fn faulted(used UInt) H1BodyFeedResult {
	return H1BodyFeedResult(ok: false, progress: true, used: used)
}

fn u8(hold b &Bytes, i UInt) Int {
	return b[i].to_int()
}

// The size in a chunk-size line, ignoring extensions and blanks around the digits, or
// -1.
fn parse_chunk_size_slice(hold bv &Bytes) Int {
	stop := bv.index_of_byte(59, 0) or bv.length()
	start := skip_blanks(bv, 0, stop)
	end := trim_blanks_end(bv, start, stop)
	if end == start or (end - start) > 16 { return -1 }

	var val = 0

	for i in start..end {
		d := hex_value(u8(bv, i))
		if d < 0 { return -1 }

		val = (val * 16) + d
	}

	return val
}

fn has_bare_cr(hold bv &Bytes) Bool {
	return bv.index_of_byte(13, 0) != null
}

// Whether a trailer line is `token: value` with a plain value.
fn valid_trailer_slice(hold bv &Bytes) Bool {
	colon := bv.index_of_byte(58, 0) or 0
	return (
		header_valid_name_range(bv, 0, colon)
		and header_valid_value_range(bv, colon + 1, bv.length() - colon - 1)
	)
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
fn var H1BodyDecoder.add_line_byte(b Int) Bool {
	if self.state == H1_DEC_SIZE {
		self.size_len += 1
		if self.size_len > MAX_CHUNK_LINE { return false }
	} else {
		self.trailer_len += 1
		if self.trailer_len > MAX_TRAILER_BYTES { return false }
	}

	self.line.append(to_u8(b))
	return true
}

// Ends a chunk-size line of `clean_len` bytes (without CRLF); returns false on a fault.
fn var H1BodyDecoder.end_size_line(clean_len UInt) Bool {
	size := parse_chunk_size_slice(self.line.view(0, clean_len))
	self.reset_line()
	if size < 0 { return false }

	if size == 0 {
		self.state = H1_DEC_TRAILER
	} else {
		self.remaining = size.to_uint64() or 0
		self.state = H1_DEC_DATA
	}

	return true
}

// Ends a trailer line of `clean_len` bytes; an empty one ends the body.
fn var H1BodyDecoder.end_trailer_line(clean_len UInt) Bool {
	if clean_len == 0 {
		self.line.clear()
		self.state = H1_DEC_DONE
		return true
	}

	valid := valid_trailer_slice(self.line.view(0, clean_len))
	self.line.clear()
	return valid
}

// Ends the line being read at its `\n`; returns false on a fault.
fn var H1BodyDecoder.end_line() Bool {
	size_state := self.state == H1_DEC_SIZE
	ll := self.line.length()

	if ll == 0 or self.line.get(ll - 1) != b'\r' {
		self.reset_line()
		return false
	}

	clean_len := ll - 1

	if has_bare_cr(self.line.view(0, clean_len)) {
		self.reset_line()
		return false
	}

	if size_state { return self.end_size_line(clean_len) }

	return self.end_trailer_line(clean_len)
}

// Reads the byte after chunk data, which has to be CRLF; returns false on a fault.
fn var H1BodyDecoder.data_end_byte(b Int) Bool {
	if self.size_len == 0 {
		if b != 13 { return false }

		self.size_len = 1
		return true
	}

	if b != 10 { return false }

	self.state = H1_DEC_SIZE
	self.size_len = 0
	return true
}

// Reads one byte that is not chunk data; returns false on a fault.
fn var H1BodyDecoder.control_byte(b Int) Bool {
	if self.state == H1_DEC_DATA_END { return self.data_end_byte(b) }
	if b == 10 { return self.end_line() }

	return self.add_line_byte(b)
}

// Moves chunk data from `raw[used..]` to `out`; returns how many bytes it took.
fn var H1BodyDecoder.take_data(hold raw &Bytes, used UInt, var out &BytesBuilder) UInt {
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
	hold raw &Bytes, var out &BytesBuilder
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
		if not self.control_byte(b) { return faulted(used) }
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

export fn h1_body_is_done(hold dec &H1BodyDecoder) Bool {
	if dec.mode == H1_BODY_NONE { return true }
	if dec.mode == H1_BODY_LENGTH { return dec.remaining == 0 }
	if dec.mode == H1_BODY_CHUNKED { return dec.state == H1_DEC_DONE }

	return false
}

export fn h1_body_feed(
	var dec &H1BodyDecoder, hold raw &Bytes, var out &BytesBuilder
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

// How a request body is framed, or why the head is refused: `status` is 0 when it is
// not refused, else the response status with its `reason`.
export type H1Framing {
	has_te Bool
	kind, status Int
	length UInt
	reason String
}

// A header value in the request head: its offset and length.
type Value {
	off, len UInt
}

// The values of every header called `name` in the request head `bv`, in order.
fn field_values(hold bv &Bytes, name &String) List[Value] {
	var out List[Value] = []
	n := name.view_bytes()
	var pos = head_first_line(bv)

	while true {
		line := head_line(bv, pos)
		if line == null { return out }

		if header_eq_ci_range(bv, line.name_off, line.name_len, n) {
			out.append(Value(off: line.value_off, len: line.value_len))
		}
		pos = line.next
	}
}

type TeScan {
	tokens UInt
	bad_status Int
}

export fn bad_framing(has_te Bool, status Int, reason String) H1Framing {
	return H1Framing(
		has_te: has_te, kind: H1_BODY_NONE, length: 0, status: status, reason: reason
	)
}

export fn framed(kind Int, length UInt, has_te Bool) H1Framing {
	return H1Framing(has_te: has_te, kind: kind, length: length, status: 0, reason: "")
}

// The index of the next comma in `bv[from..to]`, or `to`.
fn coding_stop(hold bv &Bytes, from, to UInt) UInt {
	var i = from
	while i < to and bv[i] != b',' {
		i += 1
	}
	return i
}

// Counts the comma-separated codings in one value; anything but `chunked` is 501
// and an empty coding is 400.
fn scan_te_value(hold bv &Bytes, vo, vl UInt) TeScan {
	chunked := "chunked".view_bytes()
	var tokens UInt = 0
	var i = vo

	while i < vo + vl {
		start := skip_blanks(bv, i, vo + vl)
		stop := coding_stop(bv, start, vo + vl)
		end := trim_blanks_end(bv, start, stop)
		if end <= start { return TeScan(tokens: tokens, bad_status: 400) }

		tokens += 1
		if not header_eq_ci_range(bv, start, end - start, chunked) {
			return TeScan(tokens: tokens, bad_status: 501)
		}

		i = stop + 1
	}

	return TeScan(tokens: tokens, bad_status: 0)
}

fn frame_chunked(hold bv &Bytes, minor Int, values &List[Value]) H1Framing {
	if minor == 0 {
		return bad_framing(true, 400, "HTTP/1.0 does not support Transfer-Encoding")
	}

	var tokens UInt = 0

	for value in values {
		scan := scan_te_value(bv, value.off, value.len)
		if scan.bad_status == 501 {
			return bad_framing(true, 501, "unsupported transfer-encoding")
		}
		if scan.bad_status != 0 {
			return bad_framing(true, 400, "invalid Transfer-Encoding")
		}

		tokens += scan.tokens
	}

	if tokens != 1 { return bad_framing(true, 400, "invalid Transfer-Encoding") }

	return framed(H1_BODY_CHUNKED, 0, true)
}

fn frame_length(hold bv &Bytes, values &List[Value]) H1Framing {
	var parsed UInt? = null

	for value in values {
		val := decimal_value(bv, value.off, value.len)
		if val == null { return bad_framing(false, 400, "invalid Content-Length") }
		if parsed != null and parsed != val {
			return bad_framing(false, 400, "conflicting Content-Length")
		}

		parsed = val
	}

	return framed(H1_BODY_LENGTH, parsed or 0, false)
}

// How the body of the request whose head is `bv` is framed.
export fn h1_request_framing_raw(minor Int, hold bv &Bytes) H1Framing {
	te := field_values(bv, "Transfer-Encoding")
	cl := field_values(bv, "Content-Length")
	if not te.is_empty() and not cl.is_empty() {
		return bad_framing(
			true, 400, "conflicting Content-Length and Transfer-Encoding"
		)
	}
	if not te.is_empty() { return frame_chunked(bv, minor, te) }
	if not cl.is_empty() { return frame_length(bv, cl) }

	return framed(H1_BODY_NONE, 0, false)
}
