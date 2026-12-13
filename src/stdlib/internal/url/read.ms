// Reading URL text into a `Url`: an absolute URL, or a reference whose scheme and host
// may be empty. Text with user information or an opaque part (`mailto:x`) is rejected.

import (
	Bytes, BytesBuilder from "@std/bytes.ms",
	Url from "@std/net/url.ms",

	ascii_digit, ascii_letter, ascii_lower from "@std/internal/text/ascii.ms",
	utf8_sequence_size from "@std/internal/text/utf8.ms",
	EscapeMode, count_byte, empty, escape, has_control, is_canonical, is_star,
	last_index, lower_ascii, starts_with, sub, unescape, valid_encoded,
	valid_optional_port, valid_query from "@std/internal/url/escape.ms",
)

// Whether `c` may follow the first letter of a scheme, but not start one.
fn is_scheme_tail(c Int) Bool {
	return ascii_digit(c) or c == 43 or c == 45 or c == 46
}

// The length of the scheme (0 for none), or null for an empty scheme before `:`.
fn scheme_length(raw &Bytes) UInt? {
	if raw.is_empty() { return 0 }

	first := raw.get(0).to_int()
	if first == 58 { return null }
	if not ascii_letter(first) { return 0 }

	for i in 1..raw.length() {
		c := raw.get(i).to_int()
		if c == 58 { return i }
		if not ascii_letter(c) and not is_scheme_tail(c) { return 0 }
	}

	return 0
}

// The host with its zone unescaped by the zone rules; `close` is the index of the last
// `]`.
fn read_bracketed_host(host &Bytes, close UInt) Bytes? {
	var i UInt = 0

	while i + 3 <= close {
		if (
			host.get(i).to_int() == 37 and host.get(i + 1).to_int() == 50
			and host.get(i + 2).to_int() == 53
		) {
			before := unescape(host.view(0, i), EscapeMode.Host)
			zone := unescape(host.view(i, close), EscapeMode.Zone)
			after := unescape(host.view(close, host.length()), EscapeMode.Host)
			if before == null or zone == null or after == null { return null }

			return before.concat(zone).concat(after)
		}

		i += 1
	}

	return unescape(host, EscapeMode.Host)
}

// The unescaped host and port of an authority, or null when they are malformed.
fn read_joined_host(host &Bytes) Bytes? {
	if starts_with(host, "[") {
		at := last_index(host, 93)
		if at == null or not valid_optional_port(host.view(at + 1, host.length())) {
			return null
		}

		return read_bracketed_host(host, at)
	}

	colon := last_index(host, 58)
	if colon != null and not valid_optional_port(host.view(colon, host.length())) {
		return null
	}

	return unescape(host, EscapeMode.Host)
}

// Lowercases text that may hold invalid UTF-8: each bad byte becomes
// U+FFFD, and each scalar takes its first lowercase scalar.
fn lower_bytes(data &Bytes) Bytes {
	var out = BytesBuilder()
	var i UInt = 0

	while i < data.length() {
		c := data.get(i).to_int()
		var width = utf8_sequence_size(c)
		scalar := if width > 1 and i + width <= data.length() {
			data.view(i, i + width).decode_utf8()
		} else {
			null
		}

		if c < 128 {
			out.append(ascii_lower(c).to_uint8_wrapping())
		} else if scalar != null {
			out.append_bytes(scalar.lower().chars()[0].to_bytes())
		} else {
			out.append_bytes("\u{FFFD}".to_bytes())
			width = 1
		}

		i += width
	}

	return out.build()
}

// Lowercases a hostname but keeps an IPv6 zone identifier (after the first `%`), which
// is case-sensitive.
export fn lower_host(host &String) String {
	data := host.view_bytes()
	percent UInt := data.index_of_byte(37, 0) or data.length()
	lowered := lower_bytes(sub(data, 0, percent)).concat(
		sub(data, percent, data.length())
	)
	return lowered.decode_utf8() or ""
}

// A host and port read from an authority.
type Endpoint {
	host String
	port UInt16?
}

// The port in the digits `host[from..]`, or null when it passes 65535.
fn port_number(host &Bytes, from UInt) UInt16? {
	var port UInt = 0

	for i in from..host.length() {
		digit := host.get(i).to_uint64()
		if digit < 48 or digit > 57 { return null }

		port = port * 10 + (digit - 48)
		if port > 65535 { return null }
	}

	return (port.to_int() or 0).to_uint16()
}

// Where the host name starts and stops in an unescaped host and port, and where the
// port digits start.
type HostPort {
	name_at, name_stop, port_at UInt
}

fn split_host_port(joined &Bytes) HostPort {
	size UInt := joined.length()
	var stop UInt = size
	var port_at UInt = size
	colon := last_index(joined, 58)

	if colon != null and valid_optional_port(joined.view(colon, size)) {
		port_at = colon + 1
		stop = colon
	}

	var at UInt = 0

	if (
		stop >= 2 and joined.get(0).to_int() == 91
		and joined.get(stop - 1).to_int() == 93
	) {
		at = 1
		stop -= 1
	}

	return HostPort(at, stop, port_at)
}

// The host and port of `authority`, or null for user information, a port past 65535,
// bad escapes, or a colon in the host outside brackets.
fn read_endpoint(authority &Bytes) Endpoint? {
	if authority.index_of_byte(64, 0) != null { return null }

	joined := read_joined_host(authority)
	if joined == null { return null }

	split := split_host_port(joined)
	port := port_number(joined, split.port_at)
	if port == null { return null }

	name := joined.view(split.name_at, split.name_stop)
	if name.index_of_byte(58, 0) != null and not starts_with(joined, "[") {
		return null
	}

	text := lower_host(name.decode_utf8() or "")
	return Endpoint(text, if split.port_at < joined.length() { port } else { null })
}

// The escaped form of the path text `raw`: itself when it is a valid encoding, else the
// escape of what it decodes to. Null for a bad escape or a path that is not UTF-8.
export fn read_path(raw &Bytes) String? {
	if is_canonical(raw, EscapeMode.Path) { return raw.decode_utf8() }

	decoded := unescape(raw, EscapeMode.Path)
	if decoded == null or decoded.decode_utf8() == null { return null }
	if not raw.is_empty() and valid_encoded(raw, EscapeMode.Path) {
		return raw.decode_utf8()
	}
	if is_star(decoded) { return decoded.decode_utf8() }

	return escape(decoded, EscapeMode.Path).decode_utf8()
}

// The decoded fragment text, or null for a bad escape or text that is not UTF-8.
fn read_fragment(raw &Bytes) String? {
	if is_canonical(raw, EscapeMode.Fragment) { return raw.decode_utf8() }

	decoded := unescape(raw, EscapeMode.Fragment)
	if decoded == null { return null }

	return decoded.decode_utf8()
}

// Where the text before the query ends, and the query. A lone trailing `?` is an empty
// query.
type QuerySplit {
	stop UInt
	query Bytes?
}

fn split_query(raw &Bytes, start UInt) QuerySplit {
	stop := raw.length()
	lone_mark := (
		stop > start and raw.get(stop - 1).to_int() == 63
		and count_byte(raw.view(start, stop), 63) == 1
	)
	if lone_mark { return QuerySplit(stop - 1, empty()) }

	mark := raw.view(start, stop).index_of_byte(63, 0)
	if mark == null { return QuerySplit(stop, null) }

	return QuerySplit(start + mark, sub(raw, start + mark + 1, stop))
}

// Reads the part after the scheme and query: the authority, then the path.
fn read_hierarchy(rest &Bytes, var url &Url) Bool {
	var path_start UInt = 0

	if (
		starts_with(rest, "//")
		and not (starts_with(rest, "///") and url.scheme.is_empty())
	) {
		slash := rest.view(2, rest.length()).index_of_byte(47, 0) or rest.length() - 2
		path_start = slash + 2

		endpoint := read_endpoint(rest.view(2, path_start))
		if endpoint == null { return false }

		url.host = endpoint.host.clone()
		url.port = endpoint.port
	} else if not url.scheme.is_empty() and starts_with(rest, "/") {
		url.omit_host = true
	}

	path := read_path(rest.view(path_start, rest.length()))
	if path == null { return false }

	url.path = path
	return true
}

// Reads the text after the scheme and before the query.
fn read_rest(rest &Bytes, var url &Url) Bool {
	if starts_with(rest, "/") { return read_hierarchy(rest, url) }

	// Text after a scheme that does not start with `/` is an opaque URL; only an empty
	// one (`mailto:?x`) is a hierarchical URL, written without `//`.
	if not url.scheme.is_empty() {
		url.omit_host = true
		return rest.is_empty()
	}

	// A first segment with a colon would read as a scheme.
	slash := rest.index_of_byte(47, 0) or rest.length()
	if rest.view(0, slash).index_of_byte(58, 0) != null { return false }

	return read_hierarchy(rest, url)
}

fn read_head(raw &Bytes, fragment &String) Url? {
	var url = Url("", "", "", fragment.clone(), null, null, false)
	if has_control(raw) { return null }

	if is_star(raw) {
		url.path = "*"
		return url
	}

	size := scheme_length(raw)
	if size == null { return null }

	start := if size > 0 { size + 1 } else { 0 }
	url.scheme = lower_ascii(raw.view(0, size)).decode_utf8() or ""

	split := split_query(raw, start)
	query := split.query

	if query != null {
		if not valid_query(query) { return null }

		url.query = query.decode_utf8()
	}

	if not read_rest(raw.view(start, split.stop), url) { return null }

	return url
}

// Reads URL text, or null when it is malformed, has user information, or is opaque.
// The scheme and host come back lowercased; a missing scheme or host is empty.
export fn read_url(raw &Bytes) Url? {
	hash := raw.index_of_byte(35, 0) or raw.length()
	var fragment = ""

	if hash + 1 < raw.length() {
		text := read_fragment(raw.view(hash + 1, raw.length()))
		if text == null { return null }

		fragment = text
	}

	return read_head(raw.view(0, hash), fragment)
}
