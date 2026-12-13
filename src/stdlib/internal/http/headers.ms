import (
	Bytes, BytesBuilder from "@std/bytes.ms",
	is_valid from "@std/data/utf8.ms",
	HttpHeaders, headers from "@std/net/http.ms",
	Url, parse_url from "@std/net/url.ms",

	to_u8 from "@std/internal/c/int.ms",
	NO_POS from "@std/internal/runtime/count.ms",
	invalid_data from "@std/internal/runtime/errors.ms",
	ascii_lower, ascii_lower_text, ascii_upper,
	decimal_value from "@std/internal/text/ascii.ms",
)

export CANON_UPPER List[UInt8] := [
	0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
	0, 0, 0, 0, 0, 33, 0, 35, 36, 37, 38, 39, 0, 0, 42, 43, 0, 45, 46, 0, 48, 49, 50,
	51, 52, 53, 54, 55, 56, 57, 0, 0, 0, 0, 0, 0, 0, 65, 66, 67, 68, 69, 70, 71, 72, 73,
	74, 75, 76, 77, 78, 79, 80, 81, 82, 83, 84, 85, 86, 87, 88, 89, 90, 0, 0, 0, 94, 95,
	96, 65, 66, 67, 68, 69, 70, 71, 72, 73, 74, 75, 76, 77, 78, 79, 80, 81, 82, 83, 84,
	85, 86, 87, 88, 89, 90, 0, 124, 0, 126, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
	0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
	0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
	0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
	0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
	0, 0
]
export CANON_LOWER List[UInt8] := [
	0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
	0, 0, 0, 0, 0, 33, 0, 35, 36, 37, 38, 39, 0, 0, 42, 43, 0, 45, 46, 0, 48, 49, 50,
	51, 52, 53, 54, 55, 56, 57, 0, 0, 0, 0, 0, 0, 0, 97, 98, 99, 100, 101, 102, 103,
	104, 105, 106, 107, 108, 109, 110, 111, 112, 113, 114, 115, 116, 117, 118, 119, 120,
	121, 122, 0, 0, 0, 94, 95, 96, 97, 98, 99, 100, 101, 102, 103, 104, 105, 106, 107,
	108, 109, 110, 111, 112, 113, 114, 115, 116, 117, 118, 119, 120, 121, 122, 0, 124,
	0, 126, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
	0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
	0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
	0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
	0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0
]

export fn header_token_byte(b Int) Bool {
	return b >= 0 and b < 256 and CANON_LOWER[b] != 0
}

export fn header_valid_name_range(hold b &Bytes, off, len UInt) Bool {
	if len == 0 or off + len > b.length() { return false }

	var i UInt = off
	end UInt := off + len

	while i < end {
		if CANON_LOWER[b[i].to_int()] == 0 { return false }

		i += 1
	}

	return true
}

export fn header_valid_name(hold b &Bytes) Bool {
	return header_valid_name_range(b, 0, b.length())
}

export fn header_valid_value_range(hold b &Bytes, off, len UInt) Bool {
	if len == 0 { return true }
	if off + len > b.length() { return false }

	var i UInt = off
	end UInt := off + len

	while i < end {
		c := b[i]
		if (c < b' ' and c != b'\t') or c == b'\x7f' { return false }

		i += 1
	}

	return true
}

export fn header_eq_ci_range(hold a &Bytes, aoff, alen UInt, hold b &Bytes) Bool {
	blen UInt := b.length()
	if alen != blen or aoff + alen > a.length() { return false }

	var i UInt = 0

	while i < alen {
		ai := a[aoff + i].to_int()
		bi := b[i].to_int()
		ca := CANON_LOWER[ai].to_int()
		cb := CANON_LOWER[bi].to_int()
		if ca != cb or ca == 0 {
			if ascii_lower(ai) != ascii_lower(bi) { return false }
		}
		i += 1
	}

	return true
}

export fn header_eq_ci(hold a &Bytes, b &String) Bool {
	return header_eq_ci_range(a, 0, a.length(), b.view_bytes())
}

// Header values must be free of control bytes and valid UTF-8.
export fn header_valid_text(hold value &Bytes) Bool {
	return header_valid_value_range(value, 0, value.length()) and is_valid(value)
}

// Title-cases a token name (`content-type` -> `Content-Type`); other names pass
// through.
export fn header_canonical_name(name &Bytes) String {
	if not header_valid_name(name) { return name.decode_utf8() or "" }

	var out = BytesBuilder()
	out.reserve(name.length())
	header_append_canonical(out, name, 0, name.length())
	return out.build().decode_utf8() or ""
}

export fn header_append_canonical(
	var out &BytesBuilder, hold src &Bytes, off, len UInt
) Void {
	if len == 0 or off + len > src.length() { return }

	var upper = true
	var i UInt = off
	end UInt := off + len

	while i < end {
		raw := src[i]
		bi := raw.to_int()
		mapped := if upper { CANON_UPPER[bi] } else { CANON_LOWER[bi] }

		if mapped != 0 {
			out.append(mapped)
		} else {
			out.append(
				to_u8(
					if upper {
						ascii_upper(bi)
					} else {
						ascii_lower(bi)
					}
				)
			)
		}

		upper = raw == b'-'
		i += 1
	}
}

// The first index of `data[from..to]` that is not a blank (space or tab), or `to`.
export fn skip_blanks(hold data &Bytes, from, to UInt) UInt {
	var at = from
	while at < to and (data[at] == b' ' or data[at] == b'\t') {
		at += 1
	}
	return at
}

// The end of `data[from..to]` before its trailing blanks (spaces and tabs).
export fn trim_blanks_end(hold data &Bytes, from, to UInt) UInt {
	var end = to
	while end > from and (data[end - 1] == b' ' or data[end - 1] == b'\t') {
		end -= 1
	}
	return end
}

// `data` without blanks (spaces and tabs) at its ends.
export fn trim_blanks(data &Bytes) Bytes {
	start := skip_blanks(data, 0, data.length())
	return data.view(start, trim_blanks_end(data, start, data.length())).clone()
}

// One header line of a request head: where its name and its trimmed value are, and
// where the next line starts.
type HeadLine {
	name_off, name_len, value_off, value_len, next UInt
}

// The header line of the request head `head` that starts at `pos`, or null at the end
// of the head. Lines were checked when the head was parsed.
export fn head_line(hold head &Bytes, pos UInt) HeadLine? {
	if pos >= head.length() { return null }

	end := head.index_of_byte(b'\n', pos) or head.length()
	colon := head.index_of_byte(b':', pos) or end
	if colon >= end { return null }

	var value_end = if head[end - 1] == b'\r' { end - 1 } else { end }
	value_off := skip_blanks(head, colon + 1, value_end)
	value_end = trim_blanks_end(head, value_off, value_end)
	return HeadLine(
		name_off: pos, name_len: colon - pos, value_off: value_off,
		value_len: value_end - value_off, next: end + 1
	)
}

// Where the header lines of the request head `head` start: after the request line.
export fn head_first_line(hold head &Bytes) UInt {
	return (head.index_of_byte(b'\n', 0) or head.length()) + 1
}

// The index of the first `\r\n` at or after `start`, or null.
export fn find_crlf(buf &Bytes, start UInt) UInt? {
	var at = start

	while true {
		cr := buf.index_of_byte(b'\r', at)
		if cr == null or cr + 1 >= buf.length() { return null }
		if buf[cr + 1] == b'\n' { return cr }

		at = cr + 1
	}
}

// Parses a 3-digit HTTP status code at `line[from..from + 3]`, followed by a space or
// the end of the line.
export fn parse_status_code(line &Bytes, from UInt) Int? {
	if from + 3 > line.length() { return null }
	if from + 3 < line.length() and line[from + 3] != b' ' { return null }

	var value = 0

	for i in from..(from + 3) {
		b := line[i]
		if b < b'0' or b > b'9' { return null }

		value = value * 10 + (b - b'0').to_int()
	}

	return value
}

export URL_FULL := 0
export URL_SCHEME := 1
export URL_HOST := 2
export URL_PORT := 3
export URL_PATH := 4
export URL_QUERY := 5

export type HttpUrl {
	url Url
	raw_path, raw_full String
	raw_query String?
}

fn is_http_scheme(scheme &String) Bool {
	return scheme == "http" or scheme == "https"
}

fn valid_http_raw_part(raw &Bytes) Bool {
	for i in 0..raw.length() {
		b := raw[i]
		if b <= b' ' or b == 127 { return false }
	}

	return true
}

fn authority_end(raw &Bytes, from UInt) UInt {
	var i = from

	while i < raw.length() {
		b := raw[i]
		if b == b'/' or b == b'?' or b == b'#' { return i }

		i += 1
	}

	return raw.length()
}

fn split_raw_tail(text &String, raw &Bytes, path_start, frag UInt, u Url) HttpUrl {
	qmark := raw.index_of_byte(63, path_start) or frag
	path_end := qmark.min(frag)
	path := text.view(path_start, path_end).clone()
	query String? := if path_end < frag {
		text.view(path_end + 1, frag).clone()
	} else {
		null
	}
	return HttpUrl(
		url: u, raw_path: if path.is_empty() { "/" } else { path },
		raw_full: text.view(0, frag).clone(), raw_query: query
	)
}

fn parse_raw_http(text &String) HttpUrl? {
	sep := text.index_of("://")
	if sep == null { return null }

	raw := text.view_bytes()
	path_start := authority_end(raw, sep + 3)
	head := parse_url(text.view(0, path_start).clone())
	if not head.is_ok() { return null }

	u := head.get()
	if not is_http_scheme(u.scheme) or u.host.is_empty() { return null }

	frag := raw.index_of_byte(35, path_start) or raw.length()
	if not valid_http_raw_part(raw.view(path_start, frag)) { return null }

	return split_raw_tail(text, raw, path_start, frag, u)
}

fn from_url(u Url) HttpUrl? {
	if not is_http_scheme(u.scheme) or u.host.is_empty() { return null }

	formatted := u.format()
	if not formatted.is_ok() { return null }

	full := formatted.get()
	path := if u.path.is_empty() { "/" } else { u.path.clone() }
	query := u.query.clone()
	return HttpUrl(url: u, raw_path: path, raw_query: query, raw_full: full)
}

export fn http_url_parse(text &String) HttpUrl? {
	parsed := parse_url(text)
	if parsed.is_ok() { return from_url(parsed.get()) }

	return parse_raw_http(text)
}

export fn http_url_clone(url &HttpUrl) HttpUrl {
	return HttpUrl(
		url: url.url.clone(), raw_path: url.raw_path.clone(),
		raw_query: url.raw_query.clone(), raw_full: url.raw_full.clone()
	)
}

export fn http_url_resolve(base &HttpUrl, location &Bytes) HttpUrl? {
	text := location.decode_utf8()
	if text == null { return null }

	resolved := base.url.resolve(text)
	if resolved.is_ok() { return from_url(resolved.get()) }

	return parse_raw_http(text)
}

fn url_port_text(url &Url, default_port Bool) String {
	p := url.port
	if p != null { return p.to_int().to_string() }
	if default_port { return if url.scheme == "https" { "443" } else { "80" } }

	return ""
}

// One part of the URL as text, "" when absent: `which` is a `URL_*` value, and
// `default_port` fills in the scheme's port when the URL names none.
export fn http_url_part(url &HttpUrl, which Int, default_port Bool) String {
	if which == URL_SCHEME { return url.url.scheme.clone() }
	if which == URL_HOST { return url.url.host.clone() }
	if which == URL_PORT { return url_port_text(url.url, default_port) }
	if which == URL_PATH { return url.raw_path.clone() }
	if which == URL_QUERY { return (url.raw_query or "").clone() }

	return url.raw_full.clone()
}

export fn http_url_text(url &HttpUrl) String {
	return url.raw_full.clone()
}

export fn http_url_host(url &HttpUrl) String {
	return ascii_lower_text(url.url.host)
}

export fn http_url_is_https(url &HttpUrl) Bool {
	return url.url.scheme == "https"
}

export fn http_url_same_origin(a, b &HttpUrl) Bool {
	if a.url.scheme != b.url.scheme { return false }
	if http_url_host(a) != http_url_host(b) { return false }

	return http_url_part(a, URL_PORT, true) == http_url_part(b, URL_PORT, true)
}

// A header field of a response head, as sent.
type RawField {
	name, value Bytes
}

export type ParsedHead {
	status Int
	protocol String
	fields List[RawField]
}

type StatusLine {
	status Int
	protocol String
}

export fn decode_head(raw &Bytes) ParsedHead! {
	records := head_records(raw)?
	status_line := parse_status_line(records[0])?
	fields := head_fields(records)?
	return ok(ParsedHead(
		status: status_line.status, protocol: status_line.protocol, fields: fields
	))
}

// Whether the Content-Length fields of a response are all well formed and agree.
export fn content_lengths_valid(fields &List[RawField]) Bool {
	var has_first = false
	var first = Bytes([])

	for f in fields {
		if not header_eq_ci(f.name, "Content-Length") { continue }
		if decimal_value(f.value, 0, f.value.length()) == NO_POS { return false }

		if has_first {
			if first != f.value { return false }
		} else {
			first = f.value.clone()
			has_first = true
		}
	}

	return true
}

export fn find_first_field(fields &List[RawField], target &String) Bytes? {
	for f in fields {
		if header_eq_ci(f.name, target) { return f.value.clone() }
	}
	return null
}

// Whether the client asked for gzip and the response is a body it decodes: a lone gzip
// Content-Encoding.
export fn is_decodes_gzip(add_gzip Bool, method &String, fields &List[RawField]) Bool {
	if not add_gzip or method == "HEAD" { return false }
	if count_field(fields, "Content-Encoding") != 1 { return false }

	coding := find_first_field(fields, "Content-Encoding")
	if coding == null { return false }

	return header_eq_ci(coding, "gzip") or header_eq_ci(coding, "x-gzip")
}

// The headers of the response handed to the caller, in wire order and spelling. A gzip
// body the client decodes loses its Content-Encoding and Content-Length.
export fn finish_headers(fields &List[RawField], strip_gzip Bool) HttpHeaders! {
	var out = headers()

	for f in fields {
		if strip_gzip and is_gzip_framing(f.name) { continue }
		if not is_valid(f.name) or not is_valid(f.value) {
			return error(invalid_data())
		}

		name := f.name.decode_utf8() or ""
		if out.append(name, f.value).is_error() { return error(invalid_data()) }
	}

	return ok(out)
}

fn invalid_status_line() Error {
	return Error("http: server sent an invalid status line; aborted", kind: "EIO")
}

// The length-prefixed records of a raw head: the status line, then one per header
// field.
fn head_records(raw &Bytes) List[Bytes]! {
	var records List[Bytes] = []
	n UInt := raw.length()
	var at UInt = 0

	while at + 4 <= n {
		rlen := raw.uint32_be(at).get_or(0).to_uint64()
		at += 4
		if at + rlen > n { return error(Error("malformed response head", kind: "EIO")) }

		records.append(raw.slice(at, at + rlen)?)
		at += rlen
	}

	if records.is_empty() { return error(invalid_status_line()) }

	return ok(records)
}

fn parse_status_line(line &Bytes) StatusLine! {
	space := line.index_of_byte(32) or line.length()
	version := line.slice(0, space)?.decode_utf8() or ""
	protocol := if version == "HTTP/2" { "HTTP/2.0" } else { version }
	code := parse_status_code(line, space + 1)
	if code == null { return error(invalid_status_line()) }

	return ok(StatusLine(status: code, protocol: protocol))
}

// The header fields among `records` (all but the status line); a record without a name
// is skipped.
fn head_fields(records &List[Bytes]) List[RawField]! {
	var fields List[RawField] = []
	var i UInt = 1

	while i < records.length() {
		line := records[i]
		colon := line.index_of_byte(58, 0)

		if colon != null and colon > 0 {
			name := line.slice(0, colon)?
			val := trim_blanks(line.slice(colon + 1, line.length())?)
			fields.append(RawField(name: name, value: val))
		}

		i += 1
	}

	return ok(fields)
}

fn count_field(fields &List[RawField], target &String) UInt {
	var count UInt = 0
	for f in fields {
		if header_eq_ci(f.name, target) { count += 1 }
	}
	return count
}

fn is_gzip_framing(name &Bytes) Bool {
	return (
		header_eq_ci(name, "Content-Encoding") or header_eq_ci(name, "Content-Length")
	)
}
