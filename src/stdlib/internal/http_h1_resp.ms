// Writing of HTTP/1.1 responses: status lines, dates, header lines, chunks and the
// pre-formatted fast response.

import (
	Bytes, BytesBuilder from "@std/bytes.ms",

	to_u8 from "@std/internal/c_int.ms",
	header_store_append_canonical from "@std/internal/http_headers.ms",
	http_content_type_append from "@std/internal/http_wire.ms",
)

DIGITS List[UInt8] := [48, 49, 50, 51, 52, 53, 54, 55, 56, 57]

export fn h1_write_u64(var out &BytesBuilder, val UInt) Void {
	if val == 0 {
		out.append(48)
		return
	}

	var rev List[UInt8] = []
	var n UInt = val

	while n > 0 {
		rev.append((48 + (n % 10)).to_uint8() or 0)
		n /= 10
	}

	var k = rev.length()

	while k > 0 {
		k -= 1
		out.append(rev[k])
	}
}

export fn h1_write_hex(var out &BytesBuilder, val UInt) Void {
	if val == 0 {
		out.append(48)
		return
	}

	var rev List[UInt8] = []
	var n UInt = val

	while n > 0 {
		d := n % 16
		ch := if d < 10 { 48 + d } else { 87 + d }
		rev.append(ch.to_uint8() or 0)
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
	out.append(32)
	out.append_bytes(MONTHS[(mon - 1).to_uint64() or 0].view_bytes())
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

export fn h1_write_status_line(var out &BytesBuilder, status Int) Void {
	out.append_bytes("HTTP/1.1 ".view_bytes())
	h1_write_u64(out, status.to_uint64() or 0)

	text := h1_status_text(status)

	if not text.is_empty() {
		out.append(32)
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
		header_store_append_canonical(out, name, 0, name.length())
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
		return
	}

	out.append_bytes(sl.view_bytes())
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
	if keep_alive {
		out.append_bytes("\r\n\r\n".view_bytes())
		return
	}

	out.append_bytes("\r\nConnection: close\r\n\r\n".view_bytes())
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

		if spec.keep_alive {
			out.append_bytes("\r\n".view_bytes())
		} else {
			out.append_bytes("Connection: close\r\n\r\n".view_bytes())
		}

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
