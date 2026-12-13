import (
	Bytes, BytesBuilder from "@std/bytes.ms",

	to_u8 from "@std/internal/c/int.ms",
	CANON_LOWER, header_append_canonical, header_eq_ci_range, skip_blanks,
	trim_blanks_end from "@std/internal/http/headers.ms",
	http_content_type_append from "@std/internal/http/wire.ms",
	I64_MAX from "@std/internal/runtime/errors.ms",
)

// Parsing of an HTTP/1.x request head: checks every line and records what the server
// needs to frame the request, without copying names or values until the head is
// complete.

MAX_H1_BUF UInt := 1073741824

// How far a message head parsed: more bytes are needed, it is whole, or it is bad.
export enum HeadParse {
	Partial
	Complete
	Bad
}

MALFORMED := "malformed HTTP request"
TOO_LARGE := "request header fields too large"
METHODS List[String] := [
	"GET", "HEAD", "POST", "PUT", "PATCH", "DELETE", "OPTIONS", "TRACE", "CONNECT"
]
KIND_NAMES List[String] := [
	"Host", "Connection", "Expect", "Upgrade", "Content-Length", "Transfer-Encoding"
]

export type H1ParseRawResult {
	state HeadParse
	used UInt
	minor, method_code Int
	method_len, target_off, target_len UInt
	bad_status Int
	hosts, host_off, host_len UInt
	has_close, has_keep_alive, expect_continue, has_upgrade, has_cl, has_te, text Bool
	bad_reason String
}

fn parse_result(state HeadParse, status Int, reason String) H1ParseRawResult {
	return H1ParseRawResult(
		state: state, used: 0, minor: 1, method_code: 0, method_len: 0, target_off: 0,
		target_len: 0, bad_status: status, hosts: 0, host_off: 0, host_len: 0,
		has_close: false, has_keep_alive: false, expect_continue: false,
		has_upgrade: false, has_cl: false, has_te: false, text: true, bad_reason: reason
	)
}

fn partial_raw() H1ParseRawResult {
	return parse_result(HeadParse.Partial, 0, "")
}

fn bad_raw(status Int, reason String) H1ParseRawResult {
	return parse_result(HeadParse.Bad, status, reason)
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

	while i < line_end and raw[i] != b' ' {
		if CANON_LOWER[raw[i].to_int()] == 0 { return null }

		i += 1
	}

	if i == 0 or i >= line_end { return null }

	return i
}

// The index of the space ending the request target, or null.
fn target_end(hold raw &Bytes, from, line_end UInt) UInt? {
	var i = from

	while i < line_end and raw[i] != b' ' {
		if raw[i] < b' ' or raw[i] == b'\x7f' { return null }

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

	mb := raw[from + 5]
	nb := raw[from + 7]
	if raw[from + 6] != b'.' or mb < b'0' or mb > b'9' or nb < b'0' or nb > b'9' {
		return null
	}

	return ((mb - b'0').to_int() * 10) + (nb - b'0').to_int()
}

fn is_printable(b UInt8) Bool {
	return b >= b' ' and b < b'\x7f'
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
fn header_kind(hold raw &Bytes, pos, nlen UInt) Int {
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

// Whether the comma or space separated list at `bv[off..off+len]` has `target` as a
// token, ignoring case.
fn has_token_ci(hold bv &Bytes, off, len UInt, target &String) Bool {
	tb := target.view_bytes()
	var i UInt = 0

	while i < len {
		while i < len and is_separator(bv[off + i]) {
			i += 1
		}

		start := i
		while i < len and not is_separator(bv[off + i]) {
			i += 1
		}
		if i > start and header_eq_ci_range(bv, off + start, i - start, tb) {
			return true
		}
	}

	return false
}

fn is_separator(b UInt8) Bool {
	return b == b' ' or b == b'\t' or b == b','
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
fn note_header(hold raw &Bytes, kind Int, vpos, vlen UInt, var res &H1ParseRawResult) Void {
	if kind == 1 { note_host(vpos, vlen, res) }
	if kind == 2 { note_connection(raw, vpos, vlen, res) }
	if kind == 3 and header_eq_ci_range(raw, vpos, vlen, "100-continue".view_bytes()) {
		res.expect_continue = true
	}
	if kind == 4 { res.has_upgrade = true }
	if kind == 5 { res.has_cl = true }
	if kind == 6 { res.has_te = true }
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
	res.state = HeadParse.Complete
	res.used = used
	res.text = text
}

// The state of one parse: where it is, what it has seen so far, and how it ended.
type RawScan {
	limit, len, pos UInt
	valid_text, high, done Bool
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
	nl := raw.index_of_byte(b'\n', from)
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
	nl := raw.index_of_byte(b'\n', 0)
	if nl == null { return self.stalled() }
	if nl >= self.limit { return self.bad(431, TOO_LARGE) }

	line_end := if nl > 0 and raw[nl - 1] == b'\r' { nl - 1 } else { nl }
	if not self.request_line(raw, line_end) { return false }

	self.pos = nl + 1
	return true
}

// Completes the parse: `head` takes a copy of the request head.
fn var RawScan.finish(hold raw &Bytes, used UInt, var head &BytesBuilder) Bool {
	head.clear()
	head.append_bytes(raw.view(0, used))
	mark_complete(self.res, used, self.valid_text)
	self.done = true
	return true
}

// The length of the empty line ending the head at `pos`: 1 for a bare line feed,
// 2 for CRLF, 0 when the line is a header, null when a final CR has no byte after it.
fn var RawScan.blank_len(hold raw &Bytes) UInt? {
	if raw[self.pos] == b'\n' { return 1 }
	if raw[self.pos] != b'\r' { return 0 }
	if self.pos + 1 >= self.len { return null }
	if raw[self.pos + 1] == b'\n' { return 2 }

	return 0
}

// Reads the next line of the head: a header, or the empty line ending it.
fn var RawScan.next_line(hold raw &Bytes, var head &BytesBuilder) Void {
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
		self.header_line(raw)
		return
	}

	if self.pos + n - 1 >= self.limit {
		self.bad(431, TOO_LARGE)
		return
	}

	self.finish(raw, self.pos + n, head)
}

// The index of the colon ending the header name at `pos`, or null when the parse ended.
fn var RawScan.scan_name(hold raw &Bytes) UInt? {
	var k = self.pos

	while k < self.len and raw[k] != b':' {
		if CANON_LOWER[raw[k].to_int()] == 0 {
			self.bad_byte(raw, self.pos)
			return null
		}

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
		if b == b'\n' { return k }
		if b == b'\r' and k + 1 < self.len and raw[k + 1] == b'\n' { return k + 1 }

		if b >= 128 { self.high = true }

		if is_printable(b) or b == b'\t' or b >= 128 {
			k += 1
			continue
		}

		self.bad_byte(raw, k)
		return null
	}

	self.stalled()
	return null
}

// Reads one header line at `pos` and notes what it implies for the request.
fn var RawScan.header_line(hold raw &Bytes) Void {
	colon0 := self.scan_name(raw)
	if colon0 == null { return }

	colon UInt := colon0
	vpos := skip_blanks(raw, colon + 1, raw.length())
	self.high = false

	lnl0 := self.scan_value(raw, vpos)
	if lnl0 == null { return }

	lnl UInt := lnl0

	if lnl >= self.limit {
		self.bad(431, TOO_LARGE)
		return
	}

	vend := trim_blanks_end(
		raw, vpos, if raw[lnl - 1] == b'\r' { lnl - 1 } else { lnl }
	)
	nlen := colon - self.pos
	if self.high and raw.view(vpos, vend).decode_utf8() == null {
		self.valid_text = false
	}
	note_header(raw, header_kind(raw, self.pos, nlen), vpos, vend - vpos, self.res)
	self.pos = lnl + 1
}

fn h1_parse_request_core(hold raw &Bytes, max_header UInt, var head &BytesBuilder) H1ParseRawResult {
	len := raw.length()
	limit := if max_header > 0 { max_header } else { I64_MAX }
	if len > MAX_H1_BUF and len >= limit { return bad_raw(431, TOO_LARGE) }
	if len == 0 or len > MAX_H1_BUF { return bad_raw(500, "internal error") }

	var s = RawScan(
		limit: limit, len: len, pos: 0, valid_text: true, high: false, done: false,
		res: partial_raw()
	)
	if not s.first_line(raw) { return s.res }

	while not s.done {
		s.next_line(raw, head)
	}
	return s.res
}

// Parses the request head at the front of `raw`. A complete head is copied into `head`.
export fn h1_parse_request_raw(hold raw &Bytes, max_header UInt, var head &BytesBuilder) H1ParseRawResult {
	if raw.length() == 0 { return partial_raw() }
	return h1_parse_request_core(raw, max_header, head)
}

DIGITS List[UInt8] := [48, 49, 50, 51, 52, 53, 54, 55, 56, 57]

fn h1_write_u64(var out &BytesBuilder, val UInt) Void {
	if val == 0 {
		out.append(b'0')
		return
	}

	var rev List[UInt8] = []
	var n UInt = val

	while n > 0 {
		rev.append((48 + (n % 10)).to_uint8_wrapping())
		n /= 10
	}

	var k = rev.length()

	while k > 0 {
		k -= 1
		out.append(rev[k])
	}
}

fn h1_write_hex(var out &BytesBuilder, val UInt) Void {
	if val == 0 {
		out.append(b'0')
		return
	}

	var rev List[UInt8] = []
	var n UInt = val

	while n > 0 {
		d := n % 16
		ch := if d < 10 { 48 + d } else { 87 + d }
		rev.append(ch.to_uint8_wrapping())
		n /= 16
	}

	var k = rev.length()

	while k > 0 {
		k -= 1
		out.append(rev[k])
	}
}

// The status codes with a reason phrase, the common ones first.
STATUS_CODES List[Int] := [
	200, 204, 400, 404, 500, 100, 101, 102, 103, 201, 202, 203, 205, 206, 300, 301, 302,
	303, 304, 307, 308, 401, 402, 403, 405, 406, 407, 408, 409, 410, 411, 412, 413, 414,
	415, 416, 417, 421, 422, 426, 428, 429, 431, 451, 501, 502, 503, 504, 505
]
// The reason phrase of each status in `STATUS_CODES`.
STATUS_TEXTS List[String] := [
	"OK", "No Content", "Bad Request", "Not Found", "Internal Server Error", "Continue",
	"Switching Protocols", "Processing", "Early Hints", "Created", "Accepted",
	"Non-Authoritative Information", "Reset Content", "Partial Content",
	"Multiple Choices", "Moved Permanently", "Found", "See Other", "Not Modified",
	"Temporary Redirect", "Permanent Redirect", "Unauthorized", "Payment Required",
	"Forbidden", "Method Not Allowed", "Not Acceptable",
	"Proxy Authentication Required", "Request Timeout", "Conflict", "Gone",
	"Length Required", "Precondition Failed", "Content Too Large", "URI Too Long",
	"Unsupported Media Type", "Range Not Satisfiable", "Expectation Failed",
	"Misdirected Request", "Unprocessable Content", "Upgrade Required",
	"Precondition Required", "Too Many Requests", "Request Header Fields Too Large",
	"Unavailable For Legal Reasons", "Not Implemented", "Bad Gateway",
	"Service Unavailable", "Gateway Timeout", "HTTP Version Not Supported"
]
// The whole status line of each status in `STATUS_CODES`.
STATUS_LINES List[String] := [
	"HTTP/1.1 200 OK\r\n", "HTTP/1.1 204 No Content\r\n",
	"HTTP/1.1 400 Bad Request\r\n", "HTTP/1.1 404 Not Found\r\n",
	"HTTP/1.1 500 Internal Server Error\r\n", "HTTP/1.1 100 Continue\r\n",
	"HTTP/1.1 101 Switching Protocols\r\n", "HTTP/1.1 102 Processing\r\n",
	"HTTP/1.1 103 Early Hints\r\n", "HTTP/1.1 201 Created\r\n",
	"HTTP/1.1 202 Accepted\r\n", "HTTP/1.1 203 Non-Authoritative Information\r\n",
	"HTTP/1.1 205 Reset Content\r\n", "HTTP/1.1 206 Partial Content\r\n",
	"HTTP/1.1 300 Multiple Choices\r\n", "HTTP/1.1 301 Moved Permanently\r\n",
	"HTTP/1.1 302 Found\r\n", "HTTP/1.1 303 See Other\r\n",
	"HTTP/1.1 304 Not Modified\r\n", "HTTP/1.1 307 Temporary Redirect\r\n",
	"HTTP/1.1 308 Permanent Redirect\r\n", "HTTP/1.1 401 Unauthorized\r\n",
	"HTTP/1.1 402 Payment Required\r\n", "HTTP/1.1 403 Forbidden\r\n",
	"HTTP/1.1 405 Method Not Allowed\r\n", "HTTP/1.1 406 Not Acceptable\r\n",
	"HTTP/1.1 407 Proxy Authentication Required\r\n",
	"HTTP/1.1 408 Request Timeout\r\n", "HTTP/1.1 409 Conflict\r\n",
	"HTTP/1.1 410 Gone\r\n", "HTTP/1.1 411 Length Required\r\n",
	"HTTP/1.1 412 Precondition Failed\r\n", "HTTP/1.1 413 Content Too Large\r\n",
	"HTTP/1.1 414 URI Too Long\r\n", "HTTP/1.1 415 Unsupported Media Type\r\n",
	"HTTP/1.1 416 Range Not Satisfiable\r\n", "HTTP/1.1 417 Expectation Failed\r\n",
	"HTTP/1.1 421 Misdirected Request\r\n", "HTTP/1.1 422 Unprocessable Content\r\n",
	"HTTP/1.1 426 Upgrade Required\r\n", "HTTP/1.1 428 Precondition Required\r\n",
	"HTTP/1.1 429 Too Many Requests\r\n",
	"HTTP/1.1 431 Request Header Fields Too Large\r\n",
	"HTTP/1.1 451 Unavailable For Legal Reasons\r\n",
	"HTTP/1.1 501 Not Implemented\r\n", "HTTP/1.1 502 Bad Gateway\r\n",
	"HTTP/1.1 503 Service Unavailable\r\n", "HTTP/1.1 504 Gateway Timeout\r\n",
	"HTTP/1.1 505 HTTP Version Not Supported\r\n"
]

// The index of `code` in `STATUS_CODES`, or null.
fn status_index(code Int) UInt? {
	for i in 0..STATUS_CODES.length() {
		if STATUS_CODES[i] == code { return i }
	}
	return null
}

export fn h1_status_text(code Int) String {
	i := status_index(code)
	if i == null { return "" }

	return STATUS_TEXTS[i].clone()
}

// The whole `HTTP/1.1` status line of `code`, or empty when it has no reason phrase.
fn h1_status_line_str(code Int) String {
	i := status_index(code)
	if i == null { return "" }

	return STATUS_LINES[i].clone()
}

fn append_two_digits(var out &BytesBuilder, val Int) Void {
	out.append(to_u8(48 + (val / 10)))
	out.append(to_u8(48 + (val % 10)))
}

WEEKDAYS := ["Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat"]
MONTHS := [
	"Jan", "Feb", "Mar", "Apr", "May", "Jun", "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"
]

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
	out.append_bytes(WEEKDAYS[dow.to_uint64() or 0].view_bytes())
	out.append_bytes(", ".view_bytes())
	append_two_digits(out, day)
	out.append(b' ')
	out.append_bytes(MONTHS[(mon - 1).to_uint64() or 0].view_bytes())
	out.append(b' ')
	append_two_digits(out, y / 100)
	append_two_digits(out, y % 100)
	out.append(b' ')
	append_two_digits(out, hh)
	out.append(b':')
	append_two_digits(out, mm)
	out.append(b':')
	append_two_digits(out, ss)
	out.append_bytes(" GMT\r\n".view_bytes())
	return out.build()
}

export fn h1_write_status_line(var out &BytesBuilder, status Int) Void {
	out.append_bytes("HTTP/1.1 ".view_bytes())
	h1_write_u64(out, status.to_uint64() or 0)

	text := h1_status_text(status)

	if not text.is_empty() {
		out.append(b' ')
		out.append_bytes(text.view_bytes())
	}

	out.append_bytes("\r\n".view_bytes())
}

export fn h1_write_header_number(var out &BytesBuilder, name &String, val UInt) Void {
	out.append_bytes(name.view_bytes())
	out.append_bytes(": ".view_bytes())
	h1_write_u64(out, val)
	out.append_bytes("\r\n".view_bytes())
}

export fn h1_write_header_str(var out &BytesBuilder, name, val &String) Void {
	out.append_bytes(name.view_bytes())
	out.append_bytes(": ".view_bytes())
	out.append_bytes(val.view_bytes())
	out.append_bytes("\r\n".view_bytes())
}

export fn h1_write_header_line(var out &BytesBuilder, hold name, value &Bytes) Void {
	if not name.is_empty() {
		header_append_canonical(out, name, 0, name.length())
	}
	out.append_bytes(": ".view_bytes())
	out.append_bytes(value)
	out.append_bytes("\r\n".view_bytes())
}

export fn h1_write_chunk(var out &BytesBuilder, hold data &Bytes) Void {
	if data.is_empty() { return }

	h1_write_hex(out, data.length())
	out.append_bytes("\r\n".view_bytes())
	out.append_bytes(data)
	out.append_bytes("\r\n".view_bytes())
}

// What a fast response says: the status, the content type code, whether the body is
// allowed, whether the request was HEAD and whether the connection stays open.
export type FastSpec {
	status, ct_code Int
	allowed, is_head, keep_alive Bool
}

// Appends the status line of `status`.
fn put_status_line(var out &BytesBuilder, status Int) Void {
	sl := h1_status_line_str(status)

	if sl.is_empty() {
		h1_write_status_line(out, status)
	} else {
		out.append_bytes(sl.view_bytes())
	}
}

// Appends the decimal `blen`, with the short lengths done by digit.
fn put_length(var out &BytesBuilder, blen UInt) Void {
	if blen < 10 {
		out.append(DIGITS[blen])
	} else if blen < 100 {
		out.append(DIGITS[blen / 10])
		out.append(DIGITS[blen % 10])
	} else if blen < 1000 {
		out.append(DIGITS[blen / 100])
		out.append(DIGITS[(blen % 100) / 10])
		out.append(DIGITS[blen % 10])
	} else {
		h1_write_u64(out, blen)
	}
}

// Ends the head: a blank line, preceded by `Connection: close` unless it stays open.
fn put_head_end(var out &BytesBuilder, keep_alive Bool) Void {
	tail := if keep_alive { "\r\n\r\n" } else { "\r\nConnection: close\r\n\r\n" }
	out.append_bytes(tail.view_bytes())
}

// Appends the content type and the end of the head of a response that has a body.
fn put_body_head(var out &BytesBuilder, ct_code Int, keep_alive Bool) Void {
	if ct_code == 0 {
		out.append_bytes("\r\nContent-Type: text/plain; charset=utf-8".view_bytes())
	} else {
		out.append_bytes("\r\nContent-Type: ".view_bytes())
		http_content_type_append(ct_code, out)
	}

	put_head_end(out, keep_alive)
}

// Appends the status line and the `Date` and `Content-Length` start of an allowed
// response, from the cached date lines.
fn put_allowed_start(var out &BytesBuilder, status Int, hold dcache &Bytes) Void {
	if status == 200 and dcache.length() == 70 {
		out.append_bytes(dcache)
		return
	}

	put_status_line(out, status)

	if dcache.length() == 70 {
		out.append_bytes(dcache.view(17, 70))
		return
	}

	out.append_bytes(dcache)
	out.append_bytes("Content-Length: ".view_bytes())
}

// Formats a whole response head and its body into `out`, replacing what it held.
export fn h1_format_fast_response(
	var out &BytesBuilder, spec &FastSpec, hold dcache &Bytes, body &Bytes
) Void {
	out.clear()

	if not spec.allowed {
		put_status_line(out, spec.status)

		if dcache.length() == 70 {
			out.append_bytes(dcache.view(17, 54))
		} else {
			out.append_bytes(dcache)
		}

		tail := if spec.keep_alive { "\r\n" } else { "Connection: close\r\n\r\n" }
		out.append_bytes(tail.view_bytes())
		return
	}

	put_allowed_start(out, spec.status, dcache)
	put_length(out, body.length())

	if body.is_empty() {
		put_head_end(out, spec.keep_alive)
		return
	}

	put_body_head(out, spec.ct_code, spec.keep_alive)
	if not spec.is_head { out.append_bytes(body) }
}
