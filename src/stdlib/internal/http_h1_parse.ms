// Parsing of an HTTP/1.x request head into a sorted header store, without copying
// names or values until the head is complete.

import (
	Bytes, BytesBuilder from "@std/bytes.ms",

	H1RawHdrs,
	h1_ensure_ints,
	h1_group_add_value,
	h1_group_insert,
	h1_push_value,
	has_token_ci from "@std/internal/http_h1_hdrs.ms",
	CANON_LOWER,
	CANON_UPPER,
	header_eq_ci_range,
	header_search from "@std/internal/http_headers.ms",
)

I64_MAX UInt := 9223372036854775807
MAX_H1_BUF UInt := 1073741824
export H1_PARSE_PARTIAL := 0
export H1_PARSE_COMPLETE := 1
export H1_PARSE_BAD := 2
MALFORMED := "malformed HTTP request"
TOO_LARGE := "request header fields too large"
METHODS List[String] := [
	"GET", "HEAD", "POST", "PUT", "PATCH", "DELETE", "OPTIONS", "TRACE", "CONNECT"
]
KIND_NAMES List[String] := [
	"Host", "Connection", "Expect", "Upgrade", "Content-Length", "Transfer-Encoding"
]

export type H1ParseRawResult {
	state Int
	used UInt
	minor, method_code Int
	method_len, target_off, target_len UInt
	bad_status Int
	hosts, host_off, host_len UInt
	has_close, has_keep_alive, expect_continue, has_upgrade, has_cl, has_te, text Bool
	bad_reason String
}

fn parse_result(state, status Int, reason String) H1ParseRawResult {
	return H1ParseRawResult(
		state: state, used: 0, minor: 1, method_code: 0, method_len: 0, target_off: 0,
		target_len: 0, bad_status: status, hosts: 0, host_off: 0, host_len: 0,
		has_close: false, has_keep_alive: false, expect_continue: false,
		has_upgrade: false, has_cl: false, has_te: false, text: true, bad_reason: reason
	)
}

export fn partial_raw() H1ParseRawResult {
	return parse_result(H1_PARSE_PARTIAL, 0, "")
}

fn bad_raw(status Int, reason String) H1ParseRawResult {
	return parse_result(H1_PARSE_BAD, status, reason)
}

// The code of a well-known method (GET is 1), or 0.
fn fast_method_code(hold raw &Bytes, n UInt) Int {
	var k UInt = 0

	while k < METHODS.length() {
		m := METHODS[k].view_bytes()
		if m.length() == n and header_matches(raw, 0, m) {
			return (k + 1).to_int() or 0
		}

		k += 1
	}

	return 0
}

fn header_matches(hold raw &Bytes, off UInt, hold lit &Bytes) Bool {
	var i UInt = 0

	while i < lit.length() {
		if raw[off + i] != lit[i] { return false }

		i += 1
	}

	return true
}

// The index of the space ending the method, or null when the method is not a token.
fn method_end(hold raw &Bytes, line_end UInt) UInt? {
	var i UInt = 0

	while i < line_end and raw[i] != 32 {
		if CANON_LOWER[raw[i].to_int()] == 0 { return null }

		i += 1
	}

	if i == 0 or i >= line_end { return null }

	return i
}

// The index of the space ending the request target, or null.
fn target_end(hold raw &Bytes, from, line_end UInt) UInt? {
	var i = from

	while i < line_end and raw[i] != 32 {
		if raw[i] < 32 or raw[i] == 127 { return null }

		i += 1
	}

	if i == from or i >= line_end { return null }

	return i
}

// `10 * major + minor` of an `HTTP/d.d` version at `raw[from..line_end]`, or null.
fn parse_version(hold raw &Bytes, from, line_end UInt) Int? {
	if from > line_end or line_end - from != 8 {
		return null
	}
	if not header_matches(raw, from, "HTTP/".view_bytes()) { return null }

	major := raw[from + 5].to_int() - 48
	minor := raw[from + 7].to_int() - 48
	if raw[from + 6] != 46 or major < 0 or major > 9 or minor < 0 or minor > 9 {
		return null
	}

	return (major * 10) + minor
}

fn skip_blanks(hold raw &Bytes, from UInt) UInt {
	var i = from
	while i < raw.length() and (raw[i] == 32 or raw[i] == 9) {
		i += 1
	}
	return i
}

fn is_printable(b UInt8) Bool {
	return b >= 32 and b < 127
}

// Skips four printable bytes at a time.
fn skip_printable(hold raw &Bytes, from UInt) UInt {
	var i = from
	while (
		i + 4 <= raw.length() and is_printable(raw[i]) and is_printable(raw[i + 1])
		and is_printable(raw[i + 2]) and is_printable(raw[i + 3])
	) {
		i += 4
	}
	return i
}

// Which headers the parser tracks: 1 Host, 2 Connection, 3 Expect, 4 Upgrade,
// 5 Content-Length, 6 Transfer-Encoding, else 0.
export fn header_kind(hold raw &Bytes, pos, nlen UInt) Int {
	var k UInt = 0

	while k < KIND_NAMES.length() {
		n := KIND_NAMES[k].view_bytes()
		if n.length() == nlen and header_eq_ci_range(raw, pos, nlen, n) {
			return (k + 1).to_int() or 0
		}

		k += 1
	}

	return 0
}

fn note_host(vpos, vlen UInt, var res &H1ParseRawResult) Void {
	res.hosts += 1
	if res.hosts > 1 { return }

	res.host_off = vpos
	res.host_len = vlen
}

fn note_connection(hold raw &Bytes, vpos, vlen UInt, var res &H1ParseRawResult) Void {
	if has_token_ci(raw, vpos, vlen, "close") { res.has_close = true }
	if has_token_ci(raw, vpos, vlen, "keep-alive") { res.has_keep_alive = true }
	if has_token_ci(raw, vpos, vlen, "upgrade") { res.has_upgrade = true }
}

// Records what the header `kind` (see `header_kind`) with this value implies.
export fn note_header(
	hold raw &Bytes, kind Int, vpos, vlen UInt, var res &H1ParseRawResult
) Void {
	if kind == 1 { note_host(vpos, vlen, res) }
	if kind == 2 { note_connection(raw, vpos, vlen, res) }
	if kind == 3 and header_eq_ci_range(raw, vpos, vlen, "100-continue".view_bytes()) {
		res.expect_continue = true
	}
	if kind == 4 { res.has_upgrade = true }
	if kind == 5 { res.has_cl = true }
	if kind == 6 { res.has_te = true }
}

// Rewrites every group name in the blob to canonical case ("content-type" becomes
// "Content-Type").
fn canonicalize_raw_groups(
	var blob &BytesBuilder, hold groups &List[UInt], gc UInt
) Void {
	var g UInt = 0

	while g < gc {
		noff := groups[g * 4]
		nlen := groups[(g * 4) + 1]
		var upper = true
		var i UInt = 0

		while i < nlen {
			b := blob.get(noff + i).to_int()
			c := if upper { CANON_UPPER[b] } else { CANON_LOWER[b] }
			if c != 0 and c.to_int() != b { blob.set(noff + i, c) }
			upper = b == 45
			i += 1
		}

		g += 1
	}
}

fn raw_vals_valid_utf8(hold bv &Bytes, hold vals &List[UInt], vc UInt) Bool {
	var v UInt = 0

	while v < vc {
		vo := vals[v * 2]
		vl := vals[(v * 2) + 1]
		if vl > 0 and bv.decode_utf8_range(vo, vo + vl) == null { return false }

		v += 1
	}

	return true
}

fn set_request_line(
	var res &H1ParseRawResult, hold raw &Bytes, mend, tend UInt, minor Int
) Void {
	res.minor = minor
	res.method_len = mend
	res.method_code = fast_method_code(raw, mend)
	res.target_off = mend + 1
	res.target_len = tend - mend - 1
}

fn mark_complete(var res &H1ParseRawResult, used UInt, text Bool) Void {
	res.state = H1_PARSE_COMPLETE
	res.used = used
	res.text = text
}

// The state of one parse: where it is, what it has seen so far, and how it ended.
type RawScan {
	limit, len, pos UInt
	all_canon, all_ascii, done Bool
	res H1ParseRawResult
}

// Ends the parse as a failure.
fn var RawScan.bad(status Int, reason String) Bool {
	self.res = bad_raw(status, reason)
	self.done = true
	return false
}

// Ends the parse because more input is needed, or the head is already too large.
fn var RawScan.stalled() Bool {
	if self.len >= self.limit { return self.bad(431, TOO_LARGE) }

	self.res = partial_raw()
	self.done = true
	return false
}

// Ends the parse at the invalid byte at `from`: the line may still be incomplete.
fn var RawScan.bad_byte(hold raw &Bytes, from UInt) Bool {
	nl := raw.index_of_byte(10, from)
	if nl == null { return self.stalled() }
	if nl >= self.limit { return self.bad(431, TOO_LARGE) }

	return self.bad(400, MALFORMED)
}

fn var RawScan.request_line(hold raw &Bytes, line_end UInt) Bool {
	mend0 := method_end(raw, line_end)
	if mend0 == null { return self.bad(400, MALFORMED) }

	mend UInt := mend0
	tend0 := target_end(raw, mend + 1, line_end)
	if tend0 == null { return self.bad(400, MALFORMED) }

	tend UInt := tend0
	ver0 := parse_version(raw, tend + 1, line_end)
	if ver0 == null { return self.bad(400, MALFORMED) }

	ver Int := ver0
	if ver / 10 == 0 { return self.bad(400, "unsupported HTTP version") }
	if ver / 10 != 1 or ver % 10 > 1 {
		return self.bad(505, "HTTP version not supported")
	}

	set_request_line(self.res, raw, mend, tend, ver % 10)
	self.pos = line_end
	return true
}

// Finds the end of the request line and parses it; leaves `pos` after the line.
fn var RawScan.first_line(hold raw &Bytes) Bool {
	nl := raw.index_of_byte(10, 0)
	if nl == null { return self.stalled() }
	if nl >= self.limit { return self.bad(431, TOO_LARGE) }

	line_end := if nl > 0 and raw[nl - 1] == 13 { nl - 1 } else { nl }
	if not self.request_line(raw, line_end) { return false }

	self.pos = nl + 1
	return true
}

// Completes the parse: the blob takes a copy of the head with canonical names.
fn var RawScan.finish(hold raw &Bytes, used UInt, var rh &H1RawHdrs) Bool {
	rh.blob.clear()
	rh.blob.append_bytes(raw.view(0, used))
	if not self.all_canon { canonicalize_raw_groups(rh.blob, rh.groups, rh.gc) }
	mark_complete(self.res, used, self.all_ascii)
	self.done = true
	return true
}

// The length of the empty line ending the head at `pos`: 1 for a bare line feed,
// 2 for CRLF, 0 when the line is a header, null when a final CR has no byte after it.
fn var RawScan.blank_len(hold raw &Bytes) UInt? {
	if raw[self.pos] == 10 { return 1 }
	if raw[self.pos] != 13 { return 0 }
	if self.pos + 1 >= self.len { return null }
	if raw[self.pos + 1] == 10 { return 2 }

	return 0
}

// Reads the next line of the head: a header, or the empty line ending it.
fn var RawScan.next_line(hold raw &Bytes, var rh &H1RawHdrs) Void {
	if self.pos >= self.len {
		self.stalled()
		return
	}

	blank := self.blank_len(raw)

	if blank == null {
		self.stalled()
		return
	}

	n UInt := blank

	if n == 0 {
		self.header_line(raw, rh)
		return
	}

	if self.pos + n - 1 >= self.limit {
		self.bad(431, TOO_LARGE)
		return
	}

	self.finish(raw, self.pos + n, rh)
}

// The index of the colon ending the header name at `pos`, or null when the parse ended.
fn var RawScan.scan_name(hold raw &Bytes) UInt? {
	var upper = true
	var k = self.pos

	while k < self.len and raw[k] != 58 {
		b := raw[k].to_int()
		c := if upper { CANON_UPPER[b] } else { CANON_LOWER[b] }

		if c == 0 {
			self.bad_byte(raw, self.pos)
			return null
		}

		if c != raw[k] { self.all_canon = false }
		upper = b == 45
		k += 1
	}

	if k >= self.len {
		self.stalled()
		return null
	}

	if k == self.pos {
		self.bad_byte(raw, self.pos)
		return null
	}

	return k
}

// The index of the line feed ending the value at `from`, or null when the parse ended.
fn var RawScan.scan_value(hold raw &Bytes, from UInt) UInt? {
	var k = skip_printable(raw, from)

	while k < self.len {
		b := raw[k]
		if b == 10 { return k }
		if b == 13 and k + 1 < self.len and raw[k + 1] == 10 { return k + 1 }

		if b >= 128 { self.all_ascii = false }

		if is_printable(b) or b == 9 or b >= 128 {
			k += 1
			continue
		}

		self.bad_byte(raw, k)
		return null
	}

	self.stalled()
	return null
}

// Reads one header line at `pos` into the store.
fn var RawScan.header_line(hold raw &Bytes, var rh &H1RawHdrs) Void {
	colon0 := self.scan_name(raw)
	if colon0 == null { return }

	colon UInt := colon0
	vpos := skip_blanks(raw, colon + 1)
	lnl0 := self.scan_value(raw, vpos)
	if lnl0 == null { return }

	lnl UInt := lnl0

	if lnl >= self.limit {
		self.bad(431, TOO_LARGE)
		return
	}

	var vend = if raw[lnl - 1] == 13 { lnl - 1 } else { lnl }
	while vend > vpos and (raw[vend - 1] == 32 or raw[vend - 1] == 9) {
		vend -= 1
	}

	nlen := colon - self.pos
	g := header_search(rh.groups, rh.gc, raw, raw.view(self.pos, colon), self.all_canon)

	if g.found {
		h1_group_add_value(rh, g.at, vpos, vend - vpos)
	} else {
		h1_group_insert(rh, g.at, self.pos, nlen, h1_push_value(rh, vpos, vend - vpos))
	}

	note_header(raw, header_kind(raw, self.pos, nlen), vpos, vend - vpos, self.res)
	self.pos = lnl + 1
}

fn h1_parse_request_core(hold raw &Bytes, max_header UInt, var rh &H1RawHdrs) H1ParseRawResult {
	len := raw.length()
	limit := if max_header > 0 { max_header } else { I64_MAX }
	if len > MAX_H1_BUF and len >= limit { return bad_raw(431, TOO_LARGE) }
	if len == 0 or len > MAX_H1_BUF { return bad_raw(500, "internal error") }

	var s = RawScan(
		limit: limit, len: len, pos: 0, all_canon: true, all_ascii: true, done: false,
		res: partial_raw()
	)
	rh.gc = 0
	rh.vc = 0
	if not s.first_line(raw) { return s.res }

	while not s.done {
		s.next_line(raw, rh)
	}
	return s.res
}

export fn h1_parse_request_raw(hold raw &Bytes, max_header UInt, var rh &H1RawHdrs) H1ParseRawResult {
	len := raw.length()
	if len == 0 { return partial_raw() }

	max_hdrs := (len / 3) + 2
	h1_ensure_ints(rh.groups, max_hdrs * 4)
	h1_ensure_ints(rh.vals, max_hdrs * 2)

	var res = h1_parse_request_core(raw, max_header, rh)
	if res.state == H1_PARSE_COMPLETE and not res.text {
		res.text = raw_vals_valid_utf8(
			rh.blob.view(0, rh.blob.length()), rh.vals, rh.vc
		)
	}
	return res
}
