// How a parsed request frames its body: `Content-Length`, chunked, or none.

import (
	Bytes from "@std/bytes.ms",

	H1_BODY_CHUNKED, H1_BODY_LENGTH, H1_BODY_NONE from "@std/internal/http_h1_body.ms",
	H1RawHdrs, find_raw_group_exact from "@std/internal/http_h1_hdrs.ms",
	header_eq_ci_range from "@std/internal/http_headers.ms",
)

I64_MAX := 9223372036854775807

export type H1Framing {
	ok, has_te Bool
	kind, length, bad_status Int
	bad_reason String
}

type TeScan {
	tokens, bad_status Int
}

fn bad_framing(has_te Bool, status Int, move reason String) H1Framing {
	return H1Framing(
		ok: false, has_te: has_te, kind: H1_BODY_NONE, length: 0, bad_status: status,
		bad_reason: reason
	)
}

fn framed(kind, length Int, has_te Bool) H1Framing {
	return H1Framing(
		ok: true, has_te: has_te, kind: kind, length: length, bad_status: 0,
		bad_reason: ""
	)
}

fn is_blank(b UInt8) Bool {
	return b == 32 or b == 9
}

fn skip_blanks(hold bv Bytes, from, to Int) Int {
	var i = from
	while i < to and is_blank(bv[i]) {
		i += 1
	}
	return i
}

// The index of the next comma in `bv[from..to]`, or `to`.
fn coding_stop(hold bv Bytes, from, to Int) Int {
	var i = from
	while i < to and bv[i] != 44 {
		i += 1
	}
	return i
}

// Counts the comma-separated codings in one value; anything but `chunked` is 501
// and an empty coding is 400.
fn scan_te_value(hold bv Bytes, vo, vl Int) TeScan {
	chunked := "chunked".view_bytes()
	var tokens = 0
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

fn frame_chunked(hold rh H1RawHdrs, minor, g Int) H1Framing {
	if minor == 0 {
		return bad_framing(true, 400, "HTTP/1.0 does not support Transfer-Encoding")
	}

	bv := rh.blob.view(0, rh.blob.length())
	first := rh.groups[(g * 4) + 2]
	count := rh.groups[(g * 4) + 3]
	var tokens = 0
	var v = 0

	while v < count {
		vi := (first + v) * 2
		scan := scan_te_value(bv, rh.vals[vi], rh.vals[vi + 1])
		if scan.bad_status == 501 {
			return bad_framing(true, 501, "unsupported transfer-encoding")
		}
		if scan.bad_status != 0 {
			return bad_framing(true, 400, "invalid Transfer-Encoding")
		}

		tokens += scan.tokens
		v += 1
	}

	if tokens != 1 { return bad_framing(true, 400, "invalid Transfer-Encoding") }

	return framed(H1_BODY_CHUNKED, 0, true)
}

// The decimal value of a `Content-Length` field, or -1 when it is not one.
fn parse_length(hold bv Bytes, vo, vl Int) Int {
	if vl <= 0 { return -1 }

	var val = 0
	var k = 0

	while k < vl {
		d := bv[vo + k].to_int() - 48
		if d < 0 or d > 9 or val > (I64_MAX - d) / 10 { return -1 }

		val = (val * 10) + d
		k += 1
	}

	return val
}

fn frame_length(hold rh H1RawHdrs, g Int) H1Framing {
	bv := rh.blob.view(0, rh.blob.length())
	first := rh.groups[(g * 4) + 2]
	count := rh.groups[(g * 4) + 3]
	var parsed = -1
	var v = 0

	while v < count {
		vi := (first + v) * 2
		val := parse_length(bv, rh.vals[vi], rh.vals[vi + 1])
		if val < 0 { return bad_framing(false, 400, "invalid Content-Length") }
		if parsed >= 0 and parsed != val {
			return bad_framing(false, 400, "conflicting Content-Length")
		}

		parsed = val
		v += 1
	}

	return framed(H1_BODY_LENGTH, parsed, false)
}

export fn h1_request_framing_raw(minor Int, hold rh H1RawHdrs) H1Framing {
	g_te := find_raw_group_exact(rh, "Transfer-Encoding".view_bytes())
	g_cl := find_raw_group_exact(rh, "Content-Length".view_bytes())
	if g_te >= 0 and g_cl >= 0 {
		return bad_framing(
			true, 400, "conflicting Content-Length and Transfer-Encoding"
		)
	}
	if g_te >= 0 { return frame_chunked(rh, minor, g_te) }
	if g_cl >= 0 { return frame_length(rh, g_cl) }

	return framed(H1_BODY_NONE, 0, false)
}
