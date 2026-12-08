import (
	Bytes, BytesBuilder from "@std/bytes.ms",

	CANON_LOWER,
	CANON_UPPER,
	HeaderStore,
	header_eq_ci_range,
	header_store_append_canonical,
	header_store_from_spans,
	header_store_is_text,
	header_token_byte from "@std/internal/http_headers.ms",
	http_content_type_str from "@std/internal/http_wire.ms",
)

I64_MAX := 9223372036854775807
MAX_H1_BUF := 1073741824
H1_PARSE_PARTIAL := 0
H1_PARSE_COMPLETE := 1
H1_PARSE_BAD := 2
export H1_BODY_NONE := 0
export H1_BODY_LENGTH := 1
export H1_BODY_CHUNKED := 2
export H1_BODY_UNTIL_CLOSE := 3
H1_DEC_SIZE := 0
H1_DEC_DATA := 1
H1_DEC_DATA_END := 2
H1_DEC_TRAILER := 3
export H1_DEC_DONE := 4
MAX_CHUNK_LINE := 4096
MAX_TRAILER_BYTES := 8192

export type H1ParseResult {
	state, used, minor, method_code, method_len, target_off, target_len, bad_status Int
	bad_reason String
}

export type H1RawHdrs {
	blob BytesBuilder
	groups List[Int]
	gc Int
	vals List[Int]
	vc Int
}

export type H1ParseRawResult {
	state, used, minor, method_code, method_len, target_off, target_len, bad_status, hosts, host_off, host_len Int
	has_close, has_keep_alive, expect_continue, has_upgrade, has_cl, has_te, text Bool
	bad_reason String
}

export type H1Scan {
	hosts, host_off, host_len Int
	has_close, has_keep_alive, expect_continue, has_upgrade, text Bool
}

export type H1Framing {
	ok, has_te Bool
	kind, length, bad_status Int
	bad_reason String
}

export type H1BodyDecoder {
	mode, state, remaining, size_len, trailer_len Int
	line BytesBuilder
}

export type H1BodyFeedResult {
	ok, progress Bool
	used Int
	error_text String
}

export fn h1_make_ints(cap Int) List[Int] {
	var out List[Int] = []
	var i = 0

	while i < cap {
		out.append(0)
		i += 1
	}

	return out
}

export fn h1_ensure_ints(var buf List[Int], need Int) Void {
	cur := buf.length()
	if cur >= need { return }

	var next = if cur > 0 { cur * 2 } else { 256 }
	while next < need {
		next *= 2
	}

	var i = cur

	while i < next {
		buf.append(0)
		i += 1
	}
}

fn to_u8(v Int) UInt8 {
	return v.to_uint8() or 0
}

fn u8(hold b Bytes, i Int) Int {
	return b[i].to_int()
}

fn fast_method_code(hold raw Bytes, n Int) Int {
	if n <= 0 or n > raw.length() { return 0 }

	b0 := raw[0].to_int()
	if n == 3 and b0 == 71 and raw[1] == 69 and raw[2] == 84 { return 1 }
	if n == 4 and b0 == 72 and raw[1] == 69 and raw[2] == 65 and raw[3] == 68 {
		return 2
	}
	if n == 4 and b0 == 80 and raw[1] == 79 and raw[2] == 83 and raw[3] == 84 {
		return 3
	}
	if n == 3 and b0 == 80 and raw[1] == 85 and raw[2] == 84 { return 4 }
	if (
		n == 5
		and b0 == 80
		and raw[1] == 65
		and raw[2] == 84
		and raw[3] == 67
		and raw[4] == 72
	) {
		return 5
	}
	if (
		n == 6
		and b0 == 68
		and raw[1] == 69
		and raw[2] == 76
		and raw[3] == 69
		and raw[4] == 84
		and raw[5] == 69
	) {
		return 6
	}
	if (
		n == 7
		and b0 == 79
		and raw[1] == 80
		and raw[2] == 84
		and raw[3] == 73
		and raw[4] == 79
		and raw[5] == 78
		and raw[6] == 83
	) {
		return 7
	}
	if (
		n == 5
		and b0 == 84
		and raw[1] == 82
		and raw[2] == 65
		and raw[3] == 67
		and raw[4] == 69
	) {
		return 8
	}
	if (
		n == 7
		and b0 == 67
		and raw[1] == 79
		and raw[2] == 78
		and raw[3] == 78
		and raw[4] == 69
		and raw[5] == 67
		and raw[6] == 84
	) {
		return 9
	}

	return 0
}

fn partial_result() H1ParseResult {
	return H1ParseResult(
		state: H1_PARSE_PARTIAL,
		used: 0,
		minor: 1,
		method_code: 0,
		method_len: 0,
		target_off: 0,
		target_len: 0,
		bad_status: 0,
		bad_reason: "",
	)
}

fn bad_result(status Int, move reason String) H1ParseResult {
	return H1ParseResult(
		state: H1_PARSE_BAD,
		used: 0,
		minor: 1,
		method_code: 0,
		method_len: 0,
		target_off: 0,
		target_len: 0,
		bad_status: status,
		bad_reason: reason,
	)
}

export fn h1_parse_request(
	hold raw Bytes,
	max_header Int,
	var spans List[Int],
	var hdrs HeaderStore,
) H1ParseResult {
	len := raw.length()
	if len == 0 { return partial_result() }

	limit := if max_header > 0 { max_header } else { I64_MAX }
	nl0 := raw.index_of_byte(10, 0)

	if nl0 == null {
		if len >= limit { return bad_result(431, "request header fields too large") }
		return partial_result()
	}

	nl := nl0
	if nl >= limit { return bad_result(431, "request header fields too large") }

	line_end := if nl > 0 and u8(raw, nl - 1) == 13 { nl - 1 } else { nl }
	var i = 0

	while i < line_end {
		b := u8(raw, i)
		if b == 32 { break }
		if not header_token_byte(b) { return bad_result(400, "malformed HTTP request") }

		i += 1
	}

	if i == 0 or i >= line_end {
		return bad_result(400, "malformed HTTP request")
	}

	method_len := i
	method_code := fast_method_code(raw, method_len)
	i += 1

	target_off := i

	while i < line_end {
		b := u8(raw, i)
		if b == 32 { break }
		if b < 32 or b == 127 { return bad_result(400, "malformed HTTP request") }

		i += 1
	}

	target_len := i - target_off
	if target_len == 0 or i >= line_end {
		return bad_result(400, "malformed HTTP request")
	}

	i += 1

	ver_len := line_end - i
	if (
		ver_len != 8
		or u8(raw, i) != 72
		or u8(raw, i + 1) != 84
		or u8(raw, i + 2) != 84
		or u8(raw, i + 3) != 80
		or u8(raw, i + 4) != 47
		or u8(raw, i + 6) != 46
	) {
		return bad_result(400, "malformed HTTP request")
	}

	maj_ch := u8(raw, i + 5)
	min_ch := u8(raw, i + 7)
	if maj_ch < 48 or maj_ch > 57 or min_ch < 48 or min_ch > 57 {
		return bad_result(400, "malformed HTTP request")
	}

	major := maj_ch - 48
	minor := min_ch - 48
	if major == 0 { return bad_result(400, "unsupported HTTP version") }
	if major != 1 or minor > 1 {
		return bad_result(505, "HTTP version not supported")
	}

	var pos = nl + 1
	var count = 0
	spans.clear()

	while true {
		next_nl := raw.index_of_byte(10, pos)

		if next_nl == null {
			if len >= limit {
				return bad_result(431, "request header fields too large")
			}
			return partial_result()
		}

		lnl := next_nl
		if lnl >= limit {
			return bad_result(431, "request header fields too large")
		}

		lend := if lnl > pos and u8(raw, lnl - 1) == 13 { lnl - 1 } else { lnl }

		if lend == pos {
			header_store_from_spans(raw, spans, count, hdrs)
			return H1ParseResult(
				state: H1_PARSE_COMPLETE,
				used: lnl + 1,
				minor: minor,
				method_code: method_code,
				method_len: method_len,
				target_off: target_off,
				target_len: target_len,
				bad_status: 0,
				bad_reason: "",
			)
		}

		first := u8(raw, pos)
		if first == 32 or first == 9 {
			return bad_result(400, "malformed HTTP request")
		}

		var k = pos
		var colon = -1

		while k < lend {
			b := u8(raw, k)

			if b == 58 {
				colon = k
				break
			}

			if not header_token_byte(b) {
				return bad_result(400, "malformed HTTP request")
			}

			k += 1
		}

		if colon <= pos { return bad_result(400, "malformed HTTP request") }

		var voff = colon + 1
		while voff < lend and (u8(raw, voff) == 32 or u8(raw, voff) == 9) {
			voff += 1
		}

		var vend = lend
		while vend > voff and (u8(raw, vend - 1) == 32 or u8(raw, vend - 1) == 9) {
			vend -= 1
		}

		var vk = voff

		while vk < vend {
			vb := u8(raw, vk)
			if (vb < 32 and vb != 9) or vb == 127 {
				return bad_result(400, "malformed HTTP request")
			}

			vk += 1
		}

		spans.append(pos)
		spans.append(colon - pos)
		spans.append(voff)
		spans.append(vend - voff)
		count += 1
		pos = lnl + 1
	}
}

fn has_token_ci(hold bv Bytes, off, len Int, target String) Bool {
	tb := target.view_bytes()
	var i = 0

	while i < len {
		while i < len {
			c := u8(bv, off + i)
			if c != 32 and c != 9 and c != 44 { break }

			i += 1
		}

		start := i

		while i < len {
			c := u8(bv, off + i)
			if c == 32 or c == 9 or c == 44 { break }

			i += 1
		}

		if i - start > 0 and header_eq_ci_range(bv, off + start, i - start, tb) {
			return true
		}
	}

	return false
}

export fn h1_scan(hdrs HeaderStore) H1Scan {
	var hosts = 0
	var host_off = 0
	var host_len = 0
	var has_close = false
	var has_keep_alive = false
	var expect_continue = false
	var has_upgrade = false
	gc := hdrs.groups.length() / 4
	bv := hdrs.blob.view(0, hdrs.blob.length())
	host_n := "Host".view_bytes()
	conn_n := "Connection".view_bytes()
	exp_n := "Expect".view_bytes()
	upg_n := "Upgrade".view_bytes()
	var g = 0

	while g < gc {
		base := g * 4
		noff := hdrs.groups[base]
		nlen := hdrs.groups[base + 1]
		vfirst := hdrs.groups[base + 2]
		vcount := hdrs.groups[base + 3]

		if nlen == 4 and header_eq_ci_range(bv, noff, 4, host_n) {
			hosts = vcount

			if vcount > 0 {
				host_off = hdrs.vals[vfirst * 2]
				host_len = hdrs.vals[(vfirst * 2) + 1]
			}
		} else if nlen == 10 and header_eq_ci_range(bv, noff, 10, conn_n) {
			var v = 0

			while v < vcount {
				vi := (vfirst + v) * 2
				vo := hdrs.vals[vi]
				vl := hdrs.vals[vi + 1]
				if has_token_ci(bv, vo, vl, "close") { has_close = true }
				if has_token_ci(bv, vo, vl, "keep-alive") {
					has_keep_alive = true
				}
				if has_token_ci(bv, vo, vl, "upgrade") { has_upgrade = true }
				v += 1
			}
		} else if nlen == 6 and header_eq_ci_range(bv, noff, 6, exp_n) {
			exp_v := "100-continue".view_bytes()
			var v = 0

			while v < vcount {
				vi := (vfirst + v) * 2
				if header_eq_ci_range(bv, hdrs.vals[vi], hdrs.vals[vi + 1], exp_v) {
					expect_continue = true
				}
				v += 1
			}
		} else if nlen == 7 and header_eq_ci_range(bv, noff, 7, upg_n) {
			has_upgrade = true
		}

		g += 1
	}

	return H1Scan(
		hosts: hosts,
		host_off: host_off,
		host_len: host_len,
		has_close: has_close,
		has_keep_alive: has_keep_alive,
		expect_continue: expect_continue,
		has_upgrade: has_upgrade,
		text: header_store_is_text(hdrs),
	)
}

export fn h1_scan_keep_alive(scan H1Scan, minor Int) Bool {
	if scan.has_close { return false }
	if minor == 0 { return scan.has_keep_alive }

	return true
}

fn bad_framing(has_te Bool, status Int, move reason String) H1Framing {
	return H1Framing(
		ok: false,
		has_te: has_te,
		kind: H1_BODY_NONE,
		length: 0,
		bad_status: status,
		bad_reason: reason,
	)
}

export fn h1_request_framing(minor Int, hdrs HeaderStore) H1Framing {
	var has_te = false
	var te_first = 0
	var te_count = 0
	var has_cl = false
	var cl_first = 0
	var cl_count = 0
	gc := hdrs.groups.length() / 4
	bv := hdrs.blob.view(0, hdrs.blob.length())
	te_n := "Transfer-Encoding".view_bytes()
	cl_n := "Content-Length".view_bytes()
	var g = 0

	while g < gc {
		base := g * 4
		nlen := hdrs.groups[base + 1]

		if nlen == 17 and header_eq_ci_range(bv, hdrs.groups[base], 17, te_n) {
			has_te = true
			te_first = hdrs.groups[base + 2]
			te_count = hdrs.groups[base + 3]
		} else if nlen == 14 and header_eq_ci_range(bv, hdrs.groups[base], 14, cl_n) {
			has_cl = true
			cl_first = hdrs.groups[base + 2]
			cl_count = hdrs.groups[base + 3]
		}

		g += 1
	}

	if has_te and has_cl {
		return bad_framing(
			true,
			400,
			"conflicting Content-Length and Transfer-Encoding",
		)
	}

	if has_te {
		if minor == 0 {
			return bad_framing(true, 400, "HTTP/1.0 does not support Transfer-Encoding")
		}

		chunked_s := "chunked".view_bytes()
		var chunked_count = 0
		var token_count = 0
		var v = 0

		while v < te_count {
			vi := (te_first + v) * 2
			vo := hdrs.vals[vi]
			vl := hdrs.vals[vi + 1]
			var i = 0

			while i < vl {
				while i < vl and (u8(bv, vo + i) == 32 or u8(bv, vo + i) == 9) {
					i += 1
				}

				start := i
				while i < vl and u8(bv, vo + i) != 44 {
					i += 1
				}

				var end = i
				while (
					end > start
					and (
						u8(bv, vo + end - 1) == 32
						or u8(bv, vo + end - 1) == 9
					)
				) {
					end -= 1
				}

				tlen := end - start
				if tlen <= 0 {
					return bad_framing(true, 400, "invalid Transfer-Encoding")
				}

				token_count += 1

				if header_eq_ci_range(bv, vo + start, tlen, chunked_s) {
					chunked_count += 1
				} else {
					return bad_framing(true, 501, "unsupported transfer-encoding")
				}

				if i < vl and u8(bv, vo + i) == 44 { i += 1 }
			}

			v += 1
		}

		if token_count == 0 or chunked_count != 1 or token_count > 1 {
			return bad_framing(true, 400, "invalid Transfer-Encoding")
		}

		return H1Framing(
			ok: true,
			has_te: true,
			kind: H1_BODY_CHUNKED,
			length: 0,
			bad_status: 0,
			bad_reason: "",
		)
	}

	if has_cl {
		var parsed = -1
		var v = 0

		while v < cl_count {
			vi := (cl_first + v) * 2
			vo := hdrs.vals[vi]
			vl := hdrs.vals[vi + 1]
			if vl <= 0 { return bad_framing(false, 400, "invalid Content-Length") }

			var val = 0
			var k = 0

			while k < vl {
				d := u8(bv, vo + k)
				if d < 48 or d > 57 {
					return bad_framing(false, 400, "invalid Content-Length")
				}

				digit := d - 48
				if val > (I64_MAX - digit) / 10 {
					return bad_framing(false, 400, "invalid Content-Length")
				}

				val = (val * 10) + digit
				k += 1
			}

			if parsed < 0 {
				parsed = val
			} else if parsed != val {
				return bad_framing(false, 400, "conflicting Content-Length")
			}

			v += 1
		}

		return H1Framing(
			ok: true,
			has_te: false,
			kind: H1_BODY_LENGTH,
			length: parsed,
			bad_status: 0,
			bad_reason: "",
		)
	}

	return H1Framing(
		ok: true,
		has_te: false,
		kind: H1_BODY_NONE,
		length: 0,
		bad_status: 0,
		bad_reason: "",
	)
}

export fn h1_body_new(mode, remaining Int) H1BodyDecoder {
	return H1BodyDecoder(
		mode: mode,
		state: if mode == H1_BODY_CHUNKED { H1_DEC_SIZE } else { H1_DEC_DONE },
		remaining: remaining,
		size_len: 0,
		trailer_len: 0,
		line: BytesBuilder(),
	)
}

export fn h1_body_reset(var dec H1BodyDecoder, mode, remaining Int) Void {
	dec.mode = mode
	dec.state = if mode == H1_BODY_CHUNKED { H1_DEC_SIZE } else { H1_DEC_DONE }
	dec.remaining = remaining
	dec.size_len = 0
	dec.trailer_len = 0
	dec.line.clear()
}

export fn h1_body_is_done(hold dec H1BodyDecoder) Bool {
	if dec.mode == H1_BODY_NONE { return true }
	if dec.mode == H1_BODY_LENGTH { return dec.remaining == 0 }
	if dec.mode == H1_BODY_CHUNKED { return dec.state == H1_DEC_DONE }

	return false
}

export fn h1_body_finish_on_eof(var dec H1BodyDecoder) Bool {
	if dec.mode == H1_BODY_NONE { return true }
	if dec.mode == H1_BODY_LENGTH { return dec.remaining == 0 }
	if dec.mode == H1_BODY_CHUNKED { return dec.state == H1_DEC_DONE }

	return true
}

fn hex_digit(b Int) Int {
	if b >= 48 and b <= 57 { return b - 48 }
	if b >= 65 and b <= 70 { return b - 55 }
	if b >= 97 and b <= 102 { return b - 87 }

	return -1
}

fn parse_chunk_size_slice(hold bv Bytes) Int {
	n := bv.length()
	if n <= 0 { return -1 }

	var end = 0
	while end < n and u8(bv, end) != 59 {
		end += 1
	}

	var start = 0
	while start < end and (u8(bv, start) == 32 or u8(bv, start) == 9) {
		start += 1
	}
	while end > start and (u8(bv, end - 1) == 32 or u8(bv, end - 1) == 9) {
		end -= 1
	}
	if end == start or (end - start) > 16 { return -1 }

	var val = 0
	var i = start

	while i < end {
		d := hex_digit(u8(bv, i))
		if d < 0 { return -1 }

		val = (val * 16) + d
		i += 1
	}

	return val
}

fn has_bare_cr(hold bv Bytes) Bool {
	n := bv.length()
	var i = 0

	while i < n {
		if u8(bv, i) == 13 { return true }

		i += 1
	}

	return false
}

fn valid_trailer_slice(hold bv Bytes) Bool {
	n := bv.length()
	if n <= 0 { return false }

	var i = 0
	var colon = -1

	while i < n {
		b := u8(bv, i)

		if b == 58 {
			colon = i
			break
		}

		if not header_token_byte(b) { return false }

		i += 1
	}

	if colon <= 0 { return false }

	i = colon + 1

	while i < n {
		b := u8(bv, i)
		if (b < 32 and b != 9) or b == 127 { return false }

		i += 1
	}

	return true
}

export fn h1_body_feed(
	var dec H1BodyDecoder,
	hold raw Bytes,
	var out BytesBuilder,
) H1BodyFeedResult {
	in_len := raw.length()
	if dec.mode == H1_BODY_NONE {
		return H1BodyFeedResult(ok: true, progress: false, used: 0, error_text: "")
	}

	if dec.mode == H1_BODY_LENGTH {
		take := if in_len < dec.remaining { in_len } else { dec.remaining }

		if take > 0 {
			out.append_bytes(raw.view(0, take))
			dec.remaining -= take
		}

		return H1BodyFeedResult(
			ok: true,
			progress: take > 0,
			used: take,
			error_text: "",
		)
	}

	if dec.mode == H1_BODY_UNTIL_CLOSE {
		if in_len > 0 { out.append_bytes(raw) }
		return H1BodyFeedResult(
			ok: true,
			progress: in_len > 0,
			used: in_len,
			error_text: "",
		)
	}

	var used = 0
	var progress = false

	while used < in_len and dec.state != H1_DEC_DONE {
		if dec.state == H1_DEC_SIZE or dec.state == H1_DEC_TRAILER {
			b := u8(raw, used)
			used += 1
			progress = true

			if b == 10 {
				ll := dec.line.length()

				if ll == 0 or dec.line.get(ll - 1).to_int() != 13 {
					dec.line.clear()
					dec.size_len = 0

					msg := if dec.state == H1_DEC_SIZE {
						"chunk size line must end with CRLF"
					} else {
						"trailer line must end with CRLF"
					}
					return H1BodyFeedResult(
						ok: false,
						progress: true,
						used: used,
						error_text: msg.clone(),
					)
				}

				clean_len := ll - 1

				if has_bare_cr(dec.line.view(0, clean_len)) {
					dec.line.clear()
					dec.size_len = 0

					msg := if dec.state == H1_DEC_SIZE {
						"bare CR in chunk size line"
					} else {
						"bare CR in trailer"
					}
					return H1BodyFeedResult(
						ok: false,
						progress: true,
						used: used,
						error_text: msg.clone(),
					)
				}

				if dec.state == H1_DEC_SIZE {
					sz := parse_chunk_size_slice(dec.line.view(0, clean_len))
					dec.line.clear()
					dec.size_len = 0
					if sz < 0 {
						return H1BodyFeedResult(
							ok: false,
							progress: true,
							used: used,
							error_text: "invalid chunk size",
						)
					}

					if sz == 0 {
						dec.state = H1_DEC_TRAILER
					} else {
						dec.remaining = sz
						dec.state = H1_DEC_DATA
					}
				} else {
					if clean_len == 0 {
						dec.line.clear()
						dec.state = H1_DEC_DONE
					} else {
						ok_tr := valid_trailer_slice(dec.line.view(0, clean_len))
						dec.line.clear()
						if not ok_tr {
							return H1BodyFeedResult(
								ok: false,
								progress: true,
								used: used,
								error_text: "invalid chunk trailer",
							)
						}
					}
				}
			} else {
				if dec.state == H1_DEC_SIZE {
					dec.size_len += 1
					if dec.size_len > MAX_CHUNK_LINE {
						return H1BodyFeedResult(
							ok: false,
							progress: true,
							used: used,
							error_text: "chunk header too large",
						)
					}
				} else {
					dec.trailer_len += 1
					if dec.trailer_len > MAX_TRAILER_BYTES {
						return H1BodyFeedResult(
							ok: false,
							progress: true,
							used: used,
							error_text: "chunk trailers too large",
						)
					}
				}

				dec.line.append(to_u8(b))
			}
		} else if dec.state == H1_DEC_DATA {
			avail := in_len - used
			take := if avail < dec.remaining { avail } else { dec.remaining }

			if take > 0 {
				out.append_bytes(raw.view(used, used + take))
				used += take
				dec.remaining -= take
				progress = true
			}

			if dec.remaining == 0 {
				dec.state = H1_DEC_DATA_END
				dec.size_len = 0
			}
		} else if dec.state == H1_DEC_DATA_END {
			b := u8(raw, used)
			used += 1
			progress = true

			if dec.size_len == 0 {
				if b == 13 {
					dec.size_len = 1
				} else {
					return H1BodyFeedResult(
						ok: false,
						progress: true,
						used: used,
						error_text: "invalid chunk ending",
					)
				}
			} else {
				if b != 10 {
					return H1BodyFeedResult(
						ok: false,
						progress: true,
						used: used,
						error_text: "invalid chunk ending",
					)
				}

				dec.state = H1_DEC_SIZE
				dec.size_len = 0
			}
		}
	}

	return H1BodyFeedResult(ok: true, progress: progress, used: used, error_text: "")
}

export fn h1_write_u64(var out BytesBuilder, val Int) Void {
	if val == 0 {
		out.append(48)
		return
	}

	var rev List[UInt8] = []
	var n = val

	while n > 0 {
		rev.append(to_u8(48 + (n % 10)))
		n /= 10
	}

	var k = rev.length() - 1

	while k >= 0 {
		out.append(rev[k])
		k -= 1
	}
}

export fn h1_write_hex(var out BytesBuilder, val Int) Void {
	if val == 0 {
		out.append(48)
		return
	}

	var rev List[UInt8] = []
	var n = val

	while n > 0 {
		d := n % 16
		ch := if d < 10 { 48 + d } else { 87 + d }
		rev.append(to_u8(ch))
		n /= 16
	}

	var k = rev.length() - 1

	while k >= 0 {
		out.append(rev[k])
		k -= 1
	}
}

export fn h1_status_text(code Int) String {
	if code == 200 { return "OK" }
	if code == 204 { return "No Content" }
	if code == 400 { return "Bad Request" }
	if code == 404 { return "Not Found" }
	if code == 500 { return "Internal Server Error" }
	if code == 100 { return "Continue" }
	if code == 101 { return "Switching Protocols" }
	if code == 102 { return "Processing" }
	if code == 103 { return "Early Hints" }
	if code == 201 { return "Created" }
	if code == 202 { return "Accepted" }
	if code == 203 { return "Non-Authoritative Information" }
	if code == 205 { return "Reset Content" }
	if code == 206 { return "Partial Content" }
	if code == 300 { return "Multiple Choices" }
	if code == 301 { return "Moved Permanently" }
	if code == 302 { return "Found" }
	if code == 303 { return "See Other" }
	if code == 304 { return "Not Modified" }
	if code == 307 { return "Temporary Redirect" }
	if code == 308 { return "Permanent Redirect" }
	if code == 401 { return "Unauthorized" }
	if code == 402 { return "Payment Required" }
	if code == 403 { return "Forbidden" }
	if code == 405 { return "Method Not Allowed" }
	if code == 406 { return "Not Acceptable" }
	if code == 407 { return "Proxy Authentication Required" }
	if code == 408 { return "Request Timeout" }
	if code == 409 { return "Conflict" }
	if code == 410 { return "Gone" }
	if code == 411 { return "Length Required" }
	if code == 412 { return "Precondition Failed" }
	if code == 413 { return "Content Too Large" }
	if code == 414 { return "URI Too Long" }
	if code == 415 { return "Unsupported Media Type" }
	if code == 416 { return "Range Not Satisfiable" }
	if code == 417 { return "Expectation Failed" }
	if code == 421 { return "Misdirected Request" }
	if code == 422 { return "Unprocessable Content" }
	if code == 426 { return "Upgrade Required" }
	if code == 428 { return "Precondition Required" }
	if code == 429 { return "Too Many Requests" }
	if code == 431 { return "Request Header Fields Too Large" }
	if code == 451 { return "Unavailable For Legal Reasons" }
	if code == 501 { return "Not Implemented" }
	if code == 502 { return "Bad Gateway" }
	if code == 503 { return "Service Unavailable" }
	if code == 504 { return "Gateway Timeout" }
	if code == 505 { return "HTTP Version Not Supported" }

	return ""
}

fn h1_status_line_str(code Int) String {
	if code == 200 { return "HTTP/1.1 200 OK\r\n" }
	if code == 204 { return "HTTP/1.1 204 No Content\r\n" }
	if code == 400 { return "HTTP/1.1 400 Bad Request\r\n" }
	if code == 404 { return "HTTP/1.1 404 Not Found\r\n" }
	if code == 500 { return "HTTP/1.1 500 Internal Server Error\r\n" }
	if code == 100 { return "HTTP/1.1 100 Continue\r\n" }
	if code == 101 { return "HTTP/1.1 101 Switching Protocols\r\n" }
	if code == 102 { return "HTTP/1.1 102 Processing\r\n" }
	if code == 103 { return "HTTP/1.1 103 Early Hints\r\n" }
	if code == 201 { return "HTTP/1.1 201 Created\r\n" }
	if code == 202 { return "HTTP/1.1 202 Accepted\r\n" }
	if code == 203 { return "HTTP/1.1 203 Non-Authoritative Information\r\n" }
	if code == 205 { return "HTTP/1.1 205 Reset Content\r\n" }
	if code == 206 { return "HTTP/1.1 206 Partial Content\r\n" }
	if code == 300 { return "HTTP/1.1 300 Multiple Choices\r\n" }
	if code == 301 { return "HTTP/1.1 301 Moved Permanently\r\n" }
	if code == 302 { return "HTTP/1.1 302 Found\r\n" }
	if code == 303 { return "HTTP/1.1 303 See Other\r\n" }
	if code == 304 { return "HTTP/1.1 304 Not Modified\r\n" }
	if code == 307 { return "HTTP/1.1 307 Temporary Redirect\r\n" }
	if code == 308 { return "HTTP/1.1 308 Permanent Redirect\r\n" }
	if code == 401 { return "HTTP/1.1 401 Unauthorized\r\n" }
	if code == 402 { return "HTTP/1.1 402 Payment Required\r\n" }
	if code == 403 { return "HTTP/1.1 403 Forbidden\r\n" }
	if code == 405 { return "HTTP/1.1 405 Method Not Allowed\r\n" }
	if code == 406 { return "HTTP/1.1 406 Not Acceptable\r\n" }
	if code == 407 { return "HTTP/1.1 407 Proxy Authentication Required\r\n" }
	if code == 408 { return "HTTP/1.1 408 Request Timeout\r\n" }
	if code == 409 { return "HTTP/1.1 409 Conflict\r\n" }
	if code == 410 { return "HTTP/1.1 410 Gone\r\n" }
	if code == 411 { return "HTTP/1.1 411 Length Required\r\n" }
	if code == 412 { return "HTTP/1.1 412 Precondition Failed\r\n" }
	if code == 413 { return "HTTP/1.1 413 Content Too Large\r\n" }
	if code == 414 { return "HTTP/1.1 414 URI Too Long\r\n" }
	if code == 415 { return "HTTP/1.1 415 Unsupported Media Type\r\n" }
	if code == 416 { return "HTTP/1.1 416 Range Not Satisfiable\r\n" }
	if code == 417 { return "HTTP/1.1 417 Expectation Failed\r\n" }
	if code == 421 { return "HTTP/1.1 421 Misdirected Request\r\n" }
	if code == 422 { return "HTTP/1.1 422 Unprocessable Content\r\n" }
	if code == 426 { return "HTTP/1.1 426 Upgrade Required\r\n" }
	if code == 428 { return "HTTP/1.1 428 Precondition Required\r\n" }
	if code == 429 { return "HTTP/1.1 429 Too Many Requests\r\n" }
	if code == 431 { return "HTTP/1.1 431 Request Header Fields Too Large\r\n" }
	if code == 451 { return "HTTP/1.1 451 Unavailable For Legal Reasons\r\n" }
	if code == 501 { return "HTTP/1.1 501 Not Implemented\r\n" }
	if code == 502 { return "HTTP/1.1 502 Bad Gateway\r\n" }
	if code == 503 { return "HTTP/1.1 503 Service Unavailable\r\n" }
	if code == 504 { return "HTTP/1.1 504 Gateway Timeout\r\n" }
	if code == 505 { return "HTTP/1.1 505 HTTP Version Not Supported\r\n" }

	return ""
}

fn append_two_digits(var out BytesBuilder, val Int) Void {
	out.append(to_u8(48 + (val / 10)))
	out.append(to_u8(48 + (val % 10)))
}

fn weekday_name(dow Int) String {
	if dow == 0 { return "Sun" }
	if dow == 1 { return "Mon" }
	if dow == 2 { return "Tue" }
	if dow == 3 { return "Wed" }
	if dow == 4 { return "Thu" }
	if dow == 5 { return "Fri" }

	return "Sat"
}

fn month_name(m Int) String {
	if m == 1 { return "Jan" }
	if m == 2 { return "Feb" }
	if m == 3 { return "Mar" }
	if m == 4 { return "Apr" }
	if m == 5 { return "May" }
	if m == 6 { return "Jun" }
	if m == 7 { return "Jul" }
	if m == 8 { return "Aug" }
	if m == 9 { return "Sep" }
	if m == 10 { return "Oct" }
	if m == 11 { return "Nov" }

	return "Dec"
}

export fn h1_format_date(unix_sec Int) Bytes {
	sec := if unix_sec < 0 { 0 } else { unix_sec }
	days := sec / 86400
	rem := sec % 86400
	hh := rem / 3600
	mm := (rem % 3600) / 60
	ss := rem % 60
	dow := (days + 4) % 7
	z := days + 719468
	era := z / 146097
	doe := z - (era * 146097)
	yoe := (doe - (doe / 1460) + (doe / 36524) - (doe / 146096)) / 365
	var y = yoe + (era * 400)
	doy := doe - ((365 * yoe) + (yoe / 4) - (yoe / 100))
	mp := ((5 * doy) + 2) / 153
	day := doy - (((153 * mp) + 2) / 5) + 1
	mon := if mp < 10 { mp + 3 } else { mp - 9 }
	if mon <= 2 { y += 1 }

	var out = BytesBuilder()
	out.reserve(37)
	out.append_bytes("Date: ".view_bytes())
	out.append_bytes(weekday_name(dow).view_bytes())
	out.append_bytes(", ".view_bytes())
	append_two_digits(out, day)
	out.append(32)
	out.append_bytes(month_name(mon).view_bytes())
	out.append(32)
	append_two_digits(out, y / 100)
	append_two_digits(out, y % 100)
	out.append(32)
	append_two_digits(out, hh)
	out.append(58)
	append_two_digits(out, mm)
	out.append(58)
	append_two_digits(out, ss)
	out.append_bytes(" GMT\r\n".view_bytes())
	return out.build()
}

export fn h1_write_status_line(var out BytesBuilder, status Int) Void {
	out.append_bytes("HTTP/1.1 ".view_bytes())
	h1_write_u64(out, status)

	text := h1_status_text(status)

	if not text.is_empty() {
		out.append(32)
		out.append_bytes(text.view_bytes())
	}

	out.append_bytes("\r\n".view_bytes())
}

export fn h1_write_header_number(var out BytesBuilder, name String, val Int) Void {
	out.append_bytes(name.view_bytes())
	out.append_bytes(": ".view_bytes())
	h1_write_u64(out, val)
	out.append_bytes("\r\n".view_bytes())
}

export fn h1_write_header_str(var out BytesBuilder, name, val String) Void {
	out.append_bytes(name.view_bytes())
	out.append_bytes(": ".view_bytes())
	out.append_bytes(val.view_bytes())
	out.append_bytes("\r\n".view_bytes())
}

export fn h1_write_header_line(
	var out BytesBuilder,
	hold bv Bytes,
	noff,
	nlen,
	voff,
	vlen Int,
) Void {
	if nlen > 0 { header_store_append_canonical(out, bv, noff, nlen) }
	out.append_bytes(": ".view_bytes())
	if vlen > 0 { out.append_bytes(bv.view(voff, voff + vlen)) }
	out.append_bytes("\r\n".view_bytes())
}

export fn h1_write_chunk(var out BytesBuilder, hold data Bytes) Void {
	if data.is_empty() { return }

	h1_write_hex(out, data.length())
	out.append_bytes("\r\n".view_bytes())
	out.append_bytes(data)
	out.append_bytes("\r\n".view_bytes())
}

export B_HOST_HDR List[UInt8] := [72, 111, 115, 116]
export B_TE_HDR List[UInt8] := [
	84, 114, 97, 110, 115, 102, 101, 114, 45, 69, 110, 99, 111, 100, 105, 110, 103
]
B_CL_HDR List[UInt8] := [
	67, 111, 110, 116, 101, 110, 116, 45, 76, 101, 110, 103, 116, 104
]
B_CLOSE_LC List[UInt8] := [99, 108, 111, 115, 101]
B_KEEP_ALIVE_LC List[UInt8] := [107, 101, 101, 112, 45, 97, 108, 105, 118, 101]
B_UPGRADE_LC List[UInt8] := [117, 112, 103, 114, 97, 100, 101]
B_100_CONTINUE_LC List[UInt8] := [49, 48, 48, 45, 99, 111, 110, 116, 105, 110, 117, 101]
B_CHUNKED_LC List[UInt8] := [99, 104, 117, 110, 107, 101, 100]
B_CONN_LC List[UInt8] := [99, 111, 110, 110, 101, 99, 116, 105, 111, 110]
B_EXP_LC List[UInt8] := [101, 120, 112, 101, 99, 116]
B_CL_LC List[UInt8] := [
	99, 111, 110, 116, 101, 110, 116, 45, 108, 101, 110, 103, 116, 104
]
B_TE_LC List[UInt8] := [
	116, 114, 97, 110, 115, 102, 101, 114, 45, 101, 110, 99, 111, 100, 105, 110, 103
]
DIGITS List[UInt8] := [48, 49, 50, 51, 52, 53, 54, 55, 56, 57]

fn partial_raw() H1ParseRawResult {
	return H1ParseRawResult(
		state: H1_PARSE_PARTIAL,
		used: 0,
		minor: 1,
		method_code: 0,
		method_len: 0,
		target_off: 0,
		target_len: 0,
		bad_status: 0,
		hosts: 0,
		host_off: 0,
		host_len: 0,
		has_close: false,
		has_keep_alive: false,
		expect_continue: false,
		has_upgrade: false,
		has_cl: false,
		has_te: false,
		text: true,
		bad_reason: "",
	)
}

fn bad_raw(status Int, move reason String) H1ParseRawResult {
	return H1ParseRawResult(
		state: H1_PARSE_BAD,
		used: 0,
		minor: 1,
		method_code: 0,
		method_len: 0,
		target_off: 0,
		target_len: 0,
		bad_status: status,
		hosts: 0,
		host_off: 0,
		host_len: 0,
		has_close: false,
		has_keep_alive: false,
		expect_continue: false,
		has_upgrade: false,
		has_cl: false,
		has_te: false,
		text: true,
		bad_reason: reason,
	)
}

fn check_partial_or_431_bytes(hold raw Bytes, from, len, limit Int) Int {
	if from < 0 or len > raw.length() { return 0 }

	var j = from

	while j < len {
		if raw[j] == 10 {
			if j >= limit { return 2 }
			return 1
		}

		j += 1
	}

	if len >= limit { return 2 }

	return 0
}

fn bytes_eq_ci_const(hold a Bytes, aoff, len Int, hold lower_b List[UInt8]) Bool {
	if len != lower_b.length() or aoff < 0 or aoff + len > a.length() { return false }

	var i = 0

	while i < len {
		var c = a[aoff + i].to_int()
		if c >= 65 and c <= 90 { c += 32 }
		if c != lower_b[i].to_int() { return false }

		i += 1
	}

	return true
}

fn raw_cmp_canon(hold raw Bytes, aoff, alen, boff, blen Int) Int {
	n := if alen < blen { alen } else { blen }
	rlen := raw.length()

	if n > 0 and aoff >= 0 and boff >= 0 and aoff + n <= rlen and boff + n <= rlen {
		var a_up = true
		var b_up = true
		var i = 0

		while i < n {
			ab := raw[aoff + i].to_int()
			bb := raw[boff + i].to_int()
			ca := if a_up { CANON_UPPER[ab].to_int() } else { CANON_LOWER[ab].to_int() }
			cb := if b_up { CANON_UPPER[bb].to_int() } else { CANON_LOWER[bb].to_int() }
			if ca != cb { return ca - cb }

			a_up = ab == 45
			b_up = bb == 45
			i += 1
		}
	}

	if alen == blen { return 0 }
	if alen < blen { return -1 }

	return 1
}

fn canonicalize_raw_groups(var blob BytesBuilder, hold groups List[Int], gc Int) Void {
	blen := blob.length()
	if gc <= 0 or gc * 4 > groups.length() { return }

	var g = 0

	while g < gc {
		base := g * 4
		noff := groups[base]
		nlen := groups[base + 1]

		if nlen > 0 and noff >= 0 and noff + nlen <= blen {
			var upper = true
			var i = 0

			while i < nlen {
				idx := noff + i
				b := blob.get(idx).to_int()
				c := if upper { CANON_UPPER[b] } else { CANON_LOWER[b] }
				if c != 0 and c.to_int() != b { blob.set(idx, c) }
				upper = b == 45
				i += 1
			}
		}

		g += 1
	}
}

fn raw_vals_valid_utf8(hold bv Bytes, hold vals List[Int], vc Int) Bool {
	blen := bv.length()
	if vc < 0 or vc * 2 > vals.length() { return false }

	var v = 0

	while v < vc {
		vi := v * 2
		vo := vals[vi]
		vl := vals[vi + 1]

		if vl > 0 {
			if vo < 0 or vo + vl > blen { return false }
			if bv.decode_utf8_range(vo, vo + vl) == null { return false }
		}

		v += 1
	}

	return true
}

fn h1_parse_request_core(hold raw Bytes, max_header Int, var rh H1RawHdrs) H1ParseRawResult {
	len := raw.length()
	var gcap = rh.groups.length()
	var vcap = rh.vals.length()
	limit := if max_header > 0 { max_header } else { I64_MAX }
	if len > MAX_H1_BUF and len >= limit {
		return bad_raw(431, "request header fields too large")
	}
	if (
		len <= 0
		or len > MAX_H1_BUF
		or gcap < 4
		or gcap > MAX_H1_BUF
		or vcap < 2
		or vcap > MAX_H1_BUF
	) {
		return bad_raw(500, "internal error")
	}

	nl0 := raw.index_of_byte(10, 0)

	if nl0 == null {
		if len >= limit { return bad_raw(431, "request header fields too large") }
		return partial_raw()
	}

	nl := nl0
	if nl >= limit { return bad_raw(431, "request header fields too large") }
	if nl < 0 or nl >= len { return bad_raw(400, "malformed HTTP request") }

	line_end := if nl > 0 and raw[nl - 1] == 13 { nl - 1 } else { nl }
	var i = 0

	while i < line_end {
		b := raw[i].to_int()
		if b == 32 { break }
		if CANON_LOWER[b] == 0 { return bad_raw(400, "malformed HTTP request") }

		i += 1
	}

	if i == 0 or i >= line_end { return bad_raw(400, "malformed HTTP request") }

	method_len := i
	method_code := fast_method_code(raw, method_len)
	i += 1

	target_off := i

	while i < line_end {
		b := raw[i].to_int()
		if b == 32 { break }
		if b < 32 or b == 127 { return bad_raw(400, "malformed HTTP request") }

		i += 1
	}

	target_len := i - target_off
	if target_len == 0 or i >= line_end {
		return bad_raw(400, "malformed HTTP request")
	}

	i += 1

	ver_len := line_end - i
	if (
		ver_len != 8
		or i < 0
		or i + 7 >= len
		or raw[i] != 72
		or raw[i + 1] != 84
		or raw[i + 2] != 84
		or raw[i + 3] != 80
		or raw[i + 4] != 47
		or raw[i + 6] != 46
	) {
		return bad_raw(400, "malformed HTTP request")
	}

	maj_ch := raw[i + 5].to_int()
	min_ch := raw[i + 7].to_int()
	if maj_ch < 48 or maj_ch > 57 or min_ch < 48 or min_ch > 57 {
		return bad_raw(400, "malformed HTTP request")
	}

	major := maj_ch - 48
	minor := min_ch - 48
	if major == 0 { return bad_raw(400, "unsupported HTTP version") }
	if major != 1 or minor > 1 {
		return bad_raw(505, "HTTP version not supported")
	}

	var pos = nl + 1
	var gc = 0
	var vc = 0
	var hosts = 0
	var host_off = 0
	var host_len = 0
	var has_close = false
	var has_keep_alive = false
	var expect_continue = false
	var has_upgrade = false
	var has_cl = false
	var has_te = false
	var all_ascii = true
	var all_canon = true

	while true {
		if pos >= len {
			if len >= limit { return bad_raw(431, "request header fields too large") }
			return partial_raw()
		}

		b0 := raw[pos].to_int()

		if b0 == 10 {
			if pos >= limit { return bad_raw(431, "request header fields too large") }

			used := pos + 1
			rh.blob.clear()
			if used > 0 {
				rh.blob.append_bytes(raw.view(0, used))
			}
			if not all_canon { canonicalize_raw_groups(rh.blob, rh.groups, gc) }
			rh.gc = gc
			rh.vc = vc
			return H1ParseRawResult(
				state: H1_PARSE_COMPLETE,
				used: used,
				minor: minor,
				method_code: method_code,
				method_len: method_len,
				target_off: target_off,
				target_len: target_len,
				bad_status: 0,
				hosts: hosts,
				host_off: host_off,
				host_len: host_len,
				has_close: has_close,
				has_keep_alive: has_keep_alive,
				expect_continue: expect_continue,
				has_upgrade: has_upgrade,
				has_cl: has_cl,
				has_te: has_te,
				text: all_ascii,
				bad_reason: "",
			)
		}

		if b0 == 13 {
			if pos + 1 >= len {
				if len >= limit {
					return bad_raw(431, "request header fields too large")
				}
				return partial_raw()
			}

			if raw[pos + 1] == 10 {
				if pos + 1 >= limit {
					return bad_raw(431, "request header fields too large")
				}

				used := pos + 2
				rh.blob.clear()
				if used > 0 {
					rh.blob.append_bytes(raw.view(0, used))
				}
				if not all_canon { canonicalize_raw_groups(rh.blob, rh.groups, gc) }
				rh.gc = gc
				rh.vc = vc
				return H1ParseRawResult(
					state: H1_PARSE_COMPLETE,
					used: used,
					minor: minor,
					method_code: method_code,
					method_len: method_len,
					target_off: target_off,
					target_len: target_len,
					bad_status: 0,
					hosts: hosts,
					host_off: host_off,
					host_len: host_len,
					has_close: has_close,
					has_keep_alive: has_keep_alive,
					expect_continue: expect_continue,
					has_upgrade: has_upgrade,
					has_cl: has_cl,
					has_te: has_te,
					text: all_ascii,
					bad_reason: "",
				)
			}
		}

		var upper = true
		var this_canon = true
		var k = pos
		var colon = -1

		while k < len {
			rb := raw[k]

			if rb == 58 {
				colon = k
				break
			}

			b := rb.to_int()
			c := if upper { CANON_UPPER[b] } else { CANON_LOWER[b] }

			if c == 0 {
				st := check_partial_or_431_bytes(raw, pos, len, limit)
				if st == 0 { return partial_raw() }
				if st == 2 { return bad_raw(431, "request header fields too large") }

				return bad_raw(400, "malformed HTTP request")
			}

			if c != rb { this_canon = false }
			upper = b == 45
			k += 1
		}

		if colon < 0 {
			if len >= limit { return bad_raw(431, "request header fields too large") }
			return partial_raw()
		}

		if colon <= pos {
			st := check_partial_or_431_bytes(raw, pos, len, limit)
			if st == 0 { return partial_raw() }
			if st == 2 { return bad_raw(431, "request header fields too large") }

			return bad_raw(400, "malformed HTTP request")
		}

		if not this_canon { all_canon = false }

		nlen := colon - pos
		n0 := CANON_UPPER[raw[pos].to_int()].to_int()
		var vpos = colon + 1

		while vpos < len {
			b := raw[vpos].to_int()
			if b != 32 and b != 9 { break }

			vpos += 1
		}

		var vk = vpos
		var lend = -1
		var lnl = -1

		while vk + 4 <= len {
			c0 := raw[vk]
			c1 := raw[vk + 1]
			c2 := raw[vk + 2]
			c3 := raw[vk + 3]

			if (
				c0 >= 32
				and c0 < 127
				and c1 >= 32
				and c1 < 127
				and c2 >= 32
				and c2 < 127
				and c3 >= 32
				and c3 < 127
			) {
				vk += 4
				continue
			}

			break
		}

		while vk < len {
			vb := raw[vk]

			if vb >= 32 and vb < 127 {
				vk += 1
				continue
			}

			if vb == 13 {
				if vk + 1 >= len {
					if len >= limit {
						return bad_raw(431, "request header fields too large")
					}
					return partial_raw()
				}

				if raw[vk + 1] == 10 {
					lend = vk
					lnl = vk + 1
					break
				}
			}

			if vb == 10 {
				lend = vk
				lnl = vk
				break
			}

			if vb == 9 {
				vk += 1
				continue
			}

			if vb >= 128 {
				all_ascii = false
				vk += 1
				continue
			}

			st := check_partial_or_431_bytes(raw, vk, len, limit)
			if st == 0 { return partial_raw() }
			if st == 2 { return bad_raw(431, "request header fields too large") }

			return bad_raw(400, "malformed HTTP request")
		}

		if lnl < 0 {
			if len >= limit { return bad_raw(431, "request header fields too large") }
			return partial_raw()
		}

		if lnl >= limit {
			return bad_raw(431, "request header fields too large")
		}

		var vend = lend

		while vend > vpos and vend <= len {
			tb := raw[vend - 1].to_int()
			if tb != 32 and tb != 9 { break }

			vend -= 1
		}

		vlen := vend - vpos
		noff := pos
		voff := vpos

		while gc >= 0 and gc <= MAX_H1_BUF and (gc + 1) * 4 > gcap {
			var k = 0

			while k < gcap {
				rh.groups.append(0)
				k += 1
			}

			gcap = rh.groups.length()
		}

		while vc >= 0 and vc <= MAX_H1_BUF and (vc + 1) * 2 > vcap {
			var k = 0

			while k < vcap {
				rh.vals.append(0)
				k += 1
			}

			vcap = rh.vals.length()
		}

		if (
			gc < 0
			or vc < 0
			or gc > MAX_H1_BUF
			or vc > MAX_H1_BUF
			or (gc + 1) * 4 > gcap
			or (vc + 1) * 2 > vcap
			or noff < 0
			or voff < 0
			or vlen < 0
			or pos + nlen > len
			or vpos + vlen > len
		) {
			return bad_raw(500, "internal error")
		}

		var low = 0
		var high = gc
		var hit = -1

		while low < high {
			mid := low + ((high - low) / 2)
			mbase := mid * 4
			mraw := rh.groups[mbase]
			mlen := rh.groups[mbase + 1]
			if mraw < 0 or mraw >= len or mlen < 1 or mraw + mlen > len {
				return bad_raw(500, "internal error")
			}

			var order = 0

			if all_canon {
				order = n0 - raw[mraw].to_int()

				if order == 0 {
					cmp_n := if nlen < mlen { nlen } else { mlen }

					if cmp_n > 1 and pos + cmp_n <= len and mraw + cmp_n <= len {
						var ci = 1

						while ci < cmp_n {
							ab := raw[pos + ci].to_int()
							bb := raw[mraw + ci].to_int()

							if ab != bb {
								order = ab - bb
								break
							}

							ci += 1
						}
					}

					if order == 0 {
						order = if nlen == mlen { 0 } else if nlen < mlen { -1 } else { 1 }
					}
				}
			} else {
				order = raw_cmp_canon(raw, pos, nlen, mraw, mlen)
			}

			if order > 0 {
				low = mid + 1
			} else if order < 0 {
				high = mid
			} else {
				hit = mid
				break
			}
		}

		if hit >= 0 {
			hbase := hit * 4
			if hbase < 0 or hbase + 3 >= gcap { return bad_raw(500, "internal error") }

			vfirst := rh.groups[hbase + 2]
			vcnt := rh.groups[hbase + 3]
			at := vfirst + vcnt
			if at < 0 or at > vc or (vc + 1) * 2 > vcap {
				return bad_raw(500, "internal error")
			}

			if at < vc {
				var mv = vc

				while mv > at {
					db := mv * 2
					sb := (mv - 1) * 2
					rh.vals[db] = rh.vals[sb]
					rh.vals[db + 1] = rh.vals[sb + 1]
					mv -= 1
				}

				var j = 0

				while j < gc {
					if j != hit {
						jb := (j * 4) + 2
						jv := rh.groups[jb]
						if jv >= at { rh.groups[jb] = jv + 1 }
					}

					j += 1
				}
			}

			ab := at * 2
			rh.vals[ab] = voff
			rh.vals[ab + 1] = vlen
			vc += 1
			rh.groups[hbase + 3] = vcnt + 1
		} else {
			if low < 0 or low > gc { return bad_raw(500, "internal error") }

			if low < gc {
				var mg = gc

				while mg > low {
					db := mg * 4
					sb := (mg - 1) * 4
					rh.groups[db] = rh.groups[sb]
					rh.groups[db + 1] = rh.groups[sb + 1]
					rh.groups[db + 2] = rh.groups[sb + 2]
					rh.groups[db + 3] = rh.groups[sb + 3]
					mg -= 1
				}
			}

			vb := vc * 2
			rh.vals[vb] = voff
			rh.vals[vb + 1] = vlen

			gb := low * 4
			rh.groups[gb] = noff
			rh.groups[gb + 1] = nlen
			rh.groups[gb + 2] = vc
			rh.groups[gb + 3] = 1
			vc += 1
			gc += 1
		}

		if (
			nlen == 4
			and n0 == 72
			and pos + 4 <= len
			and (raw[pos + 1] == 111 or raw[pos + 1] == 79)
			and (raw[pos + 2] == 115 or raw[pos + 2] == 83)
			and (raw[pos + 3] == 116 or raw[pos + 3] == 84)
		) {
			hosts += 1

			if hosts == 1 {
				host_off = vpos
				host_len = vlen
			}
		} else if (
			nlen == 10
			and n0 == 67
			and bytes_eq_ci_const(raw, pos, 10, B_CONN_LC)
		) {
			var ti = 0

			while ti < vlen {
				while ti < vlen {
					tc := raw[vpos + ti].to_int()
					if tc != 32 and tc != 9 and tc != 44 { break }

					ti += 1
				}

				ts := ti

				while ti < vlen {
					tc := raw[vpos + ti].to_int()
					if tc == 32 or tc == 9 or tc == 44 { break }

					ti += 1
				}

				tlen := ti - ts

				if tlen == 5 and bytes_eq_ci_const(raw, vpos + ts, 5, B_CLOSE_LC) {
					has_close = true
				} else if (
					tlen == 10
					and bytes_eq_ci_const(
						raw,
						vpos + ts,
						10,
						B_KEEP_ALIVE_LC,
					)
				) {
					has_keep_alive = true
				} else if (
					tlen == 7
					and bytes_eq_ci_const(
						raw,
						vpos + ts,
						7,
						B_UPGRADE_LC,
					)
				) {
					has_upgrade = true
				}
			}
		} else if (nlen == 6 and n0 == 69 and bytes_eq_ci_const(raw, pos, 6, B_EXP_LC)) {
			if (vlen == 12 and bytes_eq_ci_const(raw, vpos, 12, B_100_CONTINUE_LC)) {
				expect_continue = true
			}
		} else if (
			nlen == 7
			and n0 == 85
			and bytes_eq_ci_const(raw, pos, 7, B_UPGRADE_LC)
		) {
			has_upgrade = true
		} else if (nlen == 14 and n0 == 67 and bytes_eq_ci_const(raw, pos, 14, B_CL_LC)) {
			has_cl = true
		} else if (nlen == 17 and n0 == 84 and bytes_eq_ci_const(raw, pos, 17, B_TE_LC)) {
			has_te = true
		}

		pos = lnl + 1
	}
}

export fn h1_parse_request_raw(hold raw Bytes, max_header Int, var rh H1RawHdrs) H1ParseRawResult {
	len := raw.length()
	if len == 0 { return partial_raw() }

	max_hdrs := (len / 3) + 2
	if rh.groups.length() < max_hdrs * 4 { h1_ensure_ints(rh.groups, max_hdrs * 4) }
	if rh.vals.length() < max_hdrs * 2 { h1_ensure_ints(rh.vals, max_hdrs * 2) }

	var res = h1_parse_request_core(raw, max_header, rh)
	if res.state == H1_PARSE_COMPLETE and not res.text {
		res.text = raw_vals_valid_utf8(
			rh.blob.view(0, rh.blob.length()),
			rh.vals,
			rh.vc,
		)
	}
	return res
}

fn find_raw_group_exact(hold rh H1RawHdrs, hold canon_name List[UInt8]) Int {
	nlen := canon_name.length()
	bv := rh.blob.view(0, rh.blob.length())
	bcap := bv.length()
	gcap := rh.groups.length()
	var low = 0
	var high = rh.gc
	if high < 0 or high * 4 > gcap { return -1 }

	while low < high {
		mid := low + ((high - low) / 2)
		mbase := mid * 4
		moff := rh.groups[mbase]
		mlen := rh.groups[mbase + 1]
		cmp_n := if nlen < mlen { nlen } else { mlen }
		var order = 0

		if cmp_n > 0 and moff >= 0 and moff + cmp_n <= bcap {
			var i = 0

			while i < cmp_n {
				ab := canon_name[i].to_int()
				bb := bv[moff + i].to_int()

				if ab != bb {
					order = ab - bb
					break
				}

				i += 1
			}
		}

		if order == 0 {
			order = if nlen == mlen { 0 } else if nlen < mlen { -1 } else { 1 }
		}

		if order > 0 {
			low = mid + 1
		} else if order < 0 {
			high = mid
		} else {
			return mid
		}
	}

	return -1
}

export fn h1_request_framing_raw(minor Int, hold rh H1RawHdrs) H1Framing {
	g_te := find_raw_group_exact(rh, B_TE_HDR)
	g_cl := find_raw_group_exact(rh, B_CL_HDR)
	has_te := g_te >= 0
	has_cl := g_cl >= 0
	if has_te and has_cl {
		return bad_framing(
			true,
			400,
			"conflicting Content-Length and Transfer-Encoding",
		)
	}

	bv := rh.blob.view(0, rh.blob.length())
	bcap := bv.length()
	gcap := rh.groups.length()
	vcap := rh.vals.length()

	if has_te {
		if minor == 0 {
			return bad_framing(true, 400, "HTTP/1.0 does not support Transfer-Encoding")
		}
		if (g_te * 4) + 3 >= gcap {
			return bad_framing(true, 400, "invalid Transfer-Encoding")
		}

		te_first := rh.groups[(g_te * 4) + 2]
		te_count := rh.groups[(g_te * 4) + 3]
		var chunked_count = 0
		var token_count = 0
		var v = 0

		while v < te_count {
			vi := (te_first + v) * 2
			if vi < 0 or vi + 1 >= vcap {
				return bad_framing(true, 400, "invalid Transfer-Encoding")
			}

			vo := rh.vals[vi]
			vl := rh.vals[vi + 1]
			if vo < 0 or vo + vl > bcap {
				return bad_framing(true, 400, "invalid Transfer-Encoding")
			}

			var i = 0

			while i < vl {
				while i < vl and (bv[vo + i] == 32 or bv[vo + i] == 9) {
					i += 1
				}

				start := i
				while i < vl and bv[vo + i] != 44 {
					i += 1
				}

				var end = i
				while (
					end > start
					and (
						bv[vo + end - 1] == 32
						or bv[vo + end - 1] == 9
					)
				) {
					end -= 1
				}

				tlen := end - start
				if tlen <= 0 {
					return bad_framing(true, 400, "invalid Transfer-Encoding")
				}

				token_count += 1

				if bytes_eq_ci_const(bv, vo + start, tlen, B_CHUNKED_LC) {
					chunked_count += 1
				} else {
					return bad_framing(true, 501, "unsupported transfer-encoding")
				}

				if i < vl and bv[vo + i] == 44 { i += 1 }
			}

			v += 1
		}

		if token_count == 0 or chunked_count != 1 or token_count > 1 {
			return bad_framing(true, 400, "invalid Transfer-Encoding")
		}

		return H1Framing(
			ok: true,
			has_te: true,
			kind: H1_BODY_CHUNKED,
			length: 0,
			bad_status: 0,
			bad_reason: "",
		)
	}

	if has_cl {
		if (g_cl * 4) + 3 >= gcap {
			return bad_framing(false, 400, "invalid Content-Length")
		}

		cl_first := rh.groups[(g_cl * 4) + 2]
		cl_count := rh.groups[(g_cl * 4) + 3]
		var parsed = -1
		var v = 0

		while v < cl_count {
			vi := (cl_first + v) * 2
			if vi < 0 or vi + 1 >= vcap {
				return bad_framing(false, 400, "invalid Content-Length")
			}

			vo := rh.vals[vi]
			vl := rh.vals[vi + 1]
			if vl <= 0 or vo < 0 or vo + vl > bcap {
				return bad_framing(false, 400, "invalid Content-Length")
			}

			var val = 0
			var k = 0

			while k < vl {
				d := bv[vo + k].to_int()
				if d < 48 or d > 57 {
					return bad_framing(false, 400, "invalid Content-Length")
				}

				digit := d - 48
				if val > (I64_MAX - digit) / 10 {
					return bad_framing(false, 400, "invalid Content-Length")
				}

				val = (val * 10) + digit
				k += 1
			}

			if parsed < 0 {
				parsed = val
			} else if parsed != val {
				return bad_framing(false, 400, "conflicting Content-Length")
			}

			v += 1
		}

		return H1Framing(
			ok: true,
			has_te: false,
			kind: H1_BODY_LENGTH,
			length: parsed,
			bad_status: 0,
			bad_reason: "",
		)
	}

	return H1Framing(
		ok: true,
		has_te: false,
		kind: H1_BODY_NONE,
		length: 0,
		bad_status: 0,
		bad_reason: "",
	)
}

export fn h1_raw_hdrs_remove(var rh H1RawHdrs, hold canon_name List[UInt8]) Void {
	g := find_raw_group_exact(rh, canon_name)
	if g < 0 { return }

	gcap := rh.groups.length()
	vcap := rh.vals.length()
	base := g * 4
	if base + 3 >= gcap or rh.gc * 4 > gcap or rh.vc * 2 > vcap { return }

	vfirst := rh.groups[base + 2]
	vcount := rh.groups[base + 3]
	rem_g := rh.gc - 1
	var j = g

	while j < rem_g {
		db := j * 4
		sb := (j + 1) * 4
		rh.groups[db] = rh.groups[sb]
		rh.groups[db + 1] = rh.groups[sb + 1]
		rh.groups[db + 2] = rh.groups[sb + 2]
		rh.groups[db + 3] = rh.groups[sb + 3]
		j += 1
	}

	rh.gc = rem_g

	if vcount > 0 and vfirst >= 0 and vfirst + vcount <= rh.vc {
		rem_v := rh.vc - vcount
		var mv = vfirst

		while mv < rem_v {
			db := mv * 2
			sb := (mv + vcount) * 2
			rh.vals[db] = rh.vals[sb]
			rh.vals[db + 1] = rh.vals[sb + 1]
			mv += 1
		}

		rh.vc = rem_v

		var k = 0

		while k < rh.gc {
			kb := (k * 4) + 2
			jv := rh.groups[kb]
			if jv > vfirst { rh.groups[kb] = jv - vcount }
			k += 1
		}
	}
}

export fn h1_raw_hdrs_set(
	var rh H1RawHdrs,
	hold canon_name List[UInt8],
	hold val Bytes,
) Void {
	nlen := canon_name.length()
	vlen := val.length()
	g := find_raw_group_exact(rh, canon_name)

	if g >= 0 {
		voff := rh.blob.length()
		if vlen > 0 { rh.blob.append_bytes(val) }

		gcap := rh.groups.length()
		vcap := rh.vals.length()
		base := g * 4
		if base + 3 >= gcap or rh.gc * 4 > gcap or rh.vc * 2 > vcap { return }

		vfirst := rh.groups[base + 2]
		vcount := rh.groups[base + 3]
		if vfirst < 0 or vfirst >= rh.vc { return }

		if vcount > 1 and vfirst + vcount <= rh.vc {
			drop_n := vcount - 1
			rem_v := rh.vc - drop_n
			var mv = vfirst + 1

			while mv < rem_v {
				db := mv * 2
				sb := (mv + drop_n) * 2
				rh.vals[db] = rh.vals[sb]
				rh.vals[db + 1] = rh.vals[sb + 1]
				mv += 1
			}

			rh.vc = rem_v

			var j = 0

			while j < rh.gc {
				if j != g {
					jb := (j * 4) + 2
					jv := rh.groups[jb]
					if jv > vfirst { rh.groups[jb] = jv - drop_n }
				}

				j += 1
			}
		}

		vb := vfirst * 2
		rh.vals[vb] = voff
		rh.vals[vb + 1] = vlen
		rh.groups[base + 3] = 1
		return
	}

	h1_ensure_ints(rh.groups, (rh.gc + 1) * 4)
	h1_ensure_ints(rh.vals, (rh.vc + 1) * 2)

	gcap := rh.groups.length()
	vcap := rh.vals.length()
	if (rh.gc < 0 or rh.vc < 0 or (rh.gc + 1) * 4 > gcap or (rh.vc + 1) * 2 > vcap) {
		return
	}

	noff := rh.blob.length()
	var ni = 0

	while ni < nlen {
		rh.blob.append(canon_name[ni])
		ni += 1
	}

	voff := rh.blob.length()
	if vlen > 0 { rh.blob.append_bytes(val) }

	bv := rh.blob.view(0, rh.blob.length())
	bcap := bv.length()
	var low = 0
	var high = rh.gc

	while low < high {
		mid := low + ((high - low) / 2)
		mbase := mid * 4
		moff := rh.groups[mbase]
		mlen := rh.groups[mbase + 1]
		cmp_n := if nlen < mlen { nlen } else { mlen }
		var order = 0

		if cmp_n > 0 and moff >= 0 and moff + cmp_n <= bcap {
			var ci = 0

			while ci < cmp_n {
				ab := bv[noff + ci].to_int()
				bb := bv[moff + ci].to_int()

				if ab != bb {
					order = ab - bb
					break
				}

				ci += 1
			}
		}

		if order == 0 {
			order = if nlen == mlen { 0 } else if nlen < mlen { -1 } else { 1 }
		}

		if order > 0 { low = mid + 1 } else { high = mid }
	}

	if low < rh.gc {
		var mg = rh.gc

		while mg > low {
			db := mg * 4
			sb := (mg - 1) * 4
			rh.groups[db] = rh.groups[sb]
			rh.groups[db + 1] = rh.groups[sb + 1]
			rh.groups[db + 2] = rh.groups[sb + 2]
			rh.groups[db + 3] = rh.groups[sb + 3]
			mg -= 1
		}
	}

	vb := rh.vc * 2
	rh.vals[vb] = voff
	rh.vals[vb + 1] = vlen

	gb := low * 4
	rh.groups[gb] = noff
	rh.groups[gb + 1] = nlen
	rh.groups[gb + 2] = rh.vc
	rh.groups[gb + 3] = 1
	rh.vc += 1
	rh.gc += 1
}

export fn h1_format_fast_response(
	var out BytesBuilder,
	status Int,
	allowed,
	is_head,
	keep_alive Bool,
	hold dcache,
	body Bytes,
	ct_code Int,
) Void {
	out.clear()

	blen := body.length()

	if allowed {
		if status == 200 and dcache.length() == 70 {
			out.append_bytes(dcache)
		} else {
			sl := h1_status_line_str(status)

			if not sl.is_empty() {
				out.append_bytes(sl.view_bytes())
			} else {
				h1_write_status_line(out, status)
			}

			if dcache.length() == 70 {
				out.append_bytes(dcache.view(17, 70))
			} else {
				out.append_bytes(dcache)
				out.append_bytes("Content-Length: ".view_bytes())
			}
		}

		if blen < 10 {
			out.append(DIGITS[blen])
		} else if blen < 100 {
			out.append(DIGITS[blen / 10])
			out.append(DIGITS[blen % 10])
		} else if blen < 1000 {
			out.append(DIGITS[blen / 100])

			rem := blen % 100
			out.append(DIGITS[rem / 10])
			out.append(DIGITS[rem % 10])
		} else {
			h1_write_u64(out, blen)
		}

		if blen > 0 {
			if ct_code == 0 {
				if keep_alive {
					out.append_bytes(
						"\r\nContent-Type: text/plain; charset=utf-8\r\n\r\n".view_bytes()
					)
				} else {
					out.append_bytes(
						"\r\nContent-Type: text/plain; charset=utf-8\r\nConnection: close\r\n\r\n".view_bytes()
					)
				}
			} else {
				out.append_bytes("\r\nContent-Type: ".view_bytes())
				out.append_bytes(http_content_type_str(ct_code).view_bytes())

				if keep_alive {
					out.append_bytes("\r\n\r\n".view_bytes())
				} else {
					out.append_bytes("\r\nConnection: close\r\n\r\n".view_bytes())
				}
			}

			if not is_head { out.append_bytes(body) }
		} else {
			if keep_alive {
				out.append_bytes("\r\n\r\n".view_bytes())
			} else {
				out.append_bytes("\r\nConnection: close\r\n\r\n".view_bytes())
			}
		}
	} else {
		sl := h1_status_line_str(status)

		if not sl.is_empty() {
			out.append_bytes(sl.view_bytes())
		} else {
			h1_write_status_line(out, status)
		}

		if dcache.length() == 70 {
			out.append_bytes(dcache.view(17, 54))
		} else {
			out.append_bytes(dcache)
		}

		if keep_alive {
			out.append_bytes("\r\n".view_bytes())
		} else {
			out.append_bytes("Connection: close\r\n\r\n".view_bytes())
		}
	}
}
