// How a parsed request frames its body: `Content-Length`, chunked, or none.

import (
	Bytes from "@std/bytes.ms",

	H1_BODY_CHUNKED, H1_BODY_LENGTH, H1_BODY_NONE from "@std/internal/http/h1_body.ms",
	NO_POS,
	head_first_line,
	head_line,
	header_eq_ci_range from "@std/internal/http/headers.ms",
)

I64_MAX UInt := 9223372036854775807

export type H1Framing {
	ok, has_te Bool
	kind, bad_status Int
	length UInt
	bad_reason String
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

fn bad_framing(has_te Bool, status Int, reason String) H1Framing {
	return H1Framing(
		ok: false, has_te: has_te, kind: H1_BODY_NONE, length: 0, bad_status: status,
		bad_reason: reason
	)
}

fn framed(kind Int, length UInt, has_te Bool) H1Framing {
	return H1Framing(
		ok: true, has_te: has_te, kind: kind, length: length, bad_status: 0,
		bad_reason: ""
	)
}

fn is_blank(b UInt8) Bool {
	return b == 32 or b == 9
}

fn skip_blanks(hold bv &Bytes, from, to UInt) UInt {
	var i = from
	while i < to and is_blank(bv[i]) {
		i += 1
	}
	return i
}

// The index of the next comma in `bv[from..to]`, or `to`.
fn coding_stop(hold bv &Bytes, from, to UInt) UInt {
	var i = from
	while i < to and bv[i] != 44 {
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
		var end = stop
		while end > start and is_blank(bv[end - 1]) {
			end -= 1
		}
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

// The decimal value of a `Content-Length` field, or `NO_POS` when it is not one.
fn parse_length(hold bv &Bytes, vo, vl UInt) UInt {
	if vl == 0 { return NO_POS }

	var val UInt = 0
	var k UInt = 0

	while k < vl {
		d := bv[vo + k].to_uint64()
		if d < 48 or d > 57 { return NO_POS }

		digit := d - 48
		if val > (I64_MAX - digit) / 10 { return NO_POS }

		val = (val * 10) + digit
		k += 1
	}

	return val
}

fn frame_length(hold bv &Bytes, values &List[Value]) H1Framing {
	var parsed UInt = NO_POS

	for value in values {
		val := parse_length(bv, value.off, value.len)
		if val == NO_POS { return bad_framing(false, 400, "invalid Content-Length") }
		if parsed != NO_POS and parsed != val {
			return bad_framing(false, 400, "conflicting Content-Length")
		}

		parsed = val
	}

	return framed(H1_BODY_LENGTH, parsed, false)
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
