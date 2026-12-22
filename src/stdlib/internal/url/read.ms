import (
	Bytes, BytesBuilder from "@std/bytes.ms",
	Url from "@std/net/url.ms",
	is_ascii_alnum, is_ascii_letter, is_digit from "@std/unicode.ms",

	ascii_lower, ascii_lower_bytes, hex_upper_char,
	hex_value from "@std/internal/text/ascii.ms",
	utf8_sequence_size from "@std/internal/text/utf8.ms",
)

// Percent-escaping and byte-level URL rules, by the RFC 3986 rules.
//
// Text is held as bytes because it may be invalid UTF-8 after unescaping.

// The URL part an escape applies to; each part leaves different punctuation as it is.
export enum EscapeMode {
	Path
	Segment
	Host
	Zone
	UserInfo
	Query
	Fragment
}

// The punctuation `mode` leaves as it is. Letters, digits and `-._~` are never
// escaped; the query mode escapes everything else.
fn safe_punctuation(mode EscapeMode) String {
	return match mode {
		Path => "$&+=,/:;@"
		Segment => "$&+=:@"
		Host => "!\"$&'()*+,:;<=>[]"
		Zone => "!\"$&'()*+,:;<=>[]"
		UserInfo => "$&+=,;"
		Query => ""
		Fragment => "!$&()*+,/:;=?@"
	}
}

// Whether `byte` is one of the bytes of `set`.
fn in_set(set &String, byte Int) Bool {
	return set.view_bytes().index_of_byte(byte.to_uint8_wrapping(), 0) != null
}

// Whether byte c is percent-escaped in `mode`.
fn should_escape(c Int, mode EscapeMode) Bool {
	if c >= 128 { return true }
	if is_ascii_alnum(c) or in_set("-._~", c) { return false }

	return not in_set(safe_punctuation(mode), c)
}

export fn escape(text &Bytes, mode EscapeMode) Bytes {
	var plain = true

	for i in 0..text.length() {
		c := text.get(i).to_int()

		if should_escape(c, mode) {
			plain = false
			break
		}
	}

	if plain { return text.clone() }

	var out = BytesBuilder()

	for i in 0..text.length() {
		c := text.get(i).to_int()

		if c == 32 and mode == EscapeMode.Query {
			out.append(b'+')
		} else if should_escape(c, mode) {
			out.append(b'%')
			out.append(hex_upper_char(c / 16))
			out.append(hex_upper_char(c % 16))
		} else {
			out.append(c.to_uint8_wrapping())
		}
	}

	return out.build()
}

// Whether the escape at `text[i..i + 3]`, already well formed, is allowed in `mode`.
fn escape_allowed(text &Bytes, i UInt, mode EscapeMode) Bool {
	high := hex_value(text[i + 1])
	percent25 := text[i + 1] == b'2' and text[i + 2] == b'5'
	if mode == EscapeMode.Host and high < 8 and not percent25 { return false }

	if mode == EscapeMode.Zone {
		value := high * 16 + hex_value(text[i + 2])
		if not percent25 and value != 32 and should_escape(value, EscapeMode.Host) {
			return false
		}
	}

	return true
}

// Whether the `%` at `text[i]` starts a complete escape that `mode` allows.
fn escape_valid(text &Bytes, i UInt, mode EscapeMode) Bool {
	if i + 2 >= text.length() { return false }
	if hex_value(text[i + 1]) < 0 { return false }
	if hex_value(text[i + 2]) < 0 { return false }

	return escape_allowed(text, i, mode)
}

// How many bytes the text at `text[i]` takes when it is valid in `mode`: 3 for an
// escape, 1 for a byte, 0 when it is malformed or a host byte the mode forbids.
fn unit_width(text &Bytes, i UInt, mode EscapeMode) UInt {
	b := text[i]
	if b == b'%' { return if escape_valid(text, i, mode) { 3 } else { 0 } }

	host := mode == EscapeMode.Host or mode == EscapeMode.Zone
	return if host and b < 128 and should_escape(b.to_int(), mode) { 0 } else { 1 }
}

// Whether `text` holds only valid escapes and bytes in `mode`.
fn units_valid(text &Bytes, mode EscapeMode) Bool {
	var i UInt = 0

	while i < text.length() {
		width := unit_width(text, i, mode)
		if width == 0 { return false }

		i += width
	}

	return true
}

// Rewrites the escapes in text already checked by `units_valid`; a query `+` is a
// space.
fn decode_units(text &Bytes, mode EscapeMode) Bytes {
	var out = BytesBuilder()
	var i UInt = 0

	while i < text.length() {
		var byte = text[i]
		var width UInt = 1

		if byte == b'%' {
			byte = (hex_value(text[i + 1]) * 16 + hex_value(text[i + 2])).to_uint8_wrapping()
			width = 3
		} else if byte == b'+' and mode == EscapeMode.Query {
			byte = b' '
		}

		out.append(byte)
		i += width
	}

	return out.build()
}

// Unescapes `text`: null for a malformed escape or a byte the mode forbids.
export fn unescape(text &Bytes, mode EscapeMode) Bytes? {
	rewrite := (
		text.index_of_byte(b'%', 0) != null
		or (mode == EscapeMode.Query and text.index_of_byte(b'+', 0) != null)
	)

	// Nothing to validate or rewrite without `%`, a query `+` or a host byte to check.
	if not rewrite and mode != EscapeMode.Host and mode != EscapeMode.Zone {
		return text.clone()
	}
	if not units_valid(text, mode) { return null }
	if not rewrite { return text.clone() }

	return decode_units(text, mode)
}

// The bytes `data[start..stop]`.
export fn sub(data &Bytes, start, stop UInt) Bytes {
	if start > stop or stop > data.length() { return empty() }
	return data.view(start, stop).clone()
}

export fn empty() Bytes {
	return "".to_bytes()
}

// The index of the last `byte` in `data`, or null.
export fn last_index(data &Bytes, byte Int) UInt? {
	var i = data.length()

	while i > 0 {
		i -= 1
		if data.get(i).to_int() == byte { return i }
	}

	return null
}

export fn starts_with(data &Bytes, prefix &String) Bool {
	return data.starts_with(prefix.view_bytes())
}

fn has_control(data &Bytes) Bool {
	for i in 0..data.length() {
		c := data.get(i).to_int()
		if c < 32 or c == 127 { return true }
	}

	return false
}

// Whether `port` is empty or `:` and digits.
fn valid_optional_port(port &Bytes) Bool {
	if port.is_empty() { return true }
	if port.get(0) != b':' { return false }

	for i in 1..port.length() {
		c := port.get(i)
		if c < b'0' or c > b'9' { return false }
	}

	return true
}

fn is_canonical(text &Bytes, mode EscapeMode) Bool {
	for i in 0..text.length() {
		c := text.get(i).to_int()
		if c == 37 or should_escape(c, mode) { return false }
	}

	return true
}

export fn valid_encoded(text &Bytes, mode EscapeMode) Bool {
	for i in 0..text.length() {
		c := text.get(i).to_int()
		if not in_set("!%:@[]$&'()*+,", c) and should_escape(c, mode) { return false }
	}

	return true
}

export fn is_star(data &Bytes) Bool {
	return data.length() == 1 and data.get(0) == b'*'
}

// 1 for ".", 2 for "..", else 0.
export fn dot_count_range(data &Bytes, start, end UInt) UInt {
	n UInt := end - start
	if n == 0 or n > 2 { return 0 }

	for i in start..end {
		if data.get(i) != b'.' { return 0 }
	}
	return n
}

export fn valid_query(query &Bytes) Bool {
	for i in 0..query.length() {
		c := query.get(i).to_int()
		if c == 35 or c == 32 or c < 32 or c == 127 { return false }
		if (
			c == 37
			and (
				i + 2 >= query.length() or hex_value(query[i + 1]) < 0
				or hex_value(query[i + 2]) < 0
			)
		) {
			return false
		}
	}

	return true
}

// Reading URL text into a `Url`: an absolute URL, or a reference whose scheme and host
// may be empty. Text with user information or an opaque part (`mailto:x`) is rejected.

// Whether `c` may follow the first letter of a scheme, but not start one.
fn is_scheme_tail(c Int) Bool {
	return is_digit(c) or c == 43 or c == 45 or c == 46
}

// The length of the scheme (0 for none), or null for an empty scheme before `:`.
fn scheme_length(raw &Bytes) UInt? {
	if raw.is_empty() { return 0 }

	first := raw.get(0).to_int()
	if first == 58 { return null }
	if not is_ascii_letter(first) { return 0 }

	for i in 1..raw.length() {
		c := raw.get(i).to_int()
		if c == 58 { return i }
		if not is_ascii_letter(c) and not is_scheme_tail(c) { return 0 }
	}

	return 0
}

// The host with its zone unescaped by the zone rules; `close` is the index of the last
// `]`.
fn read_bracketed_host(host &Bytes, close UInt) Bytes? {
	var i UInt = 0

	while i + 3 <= close {
		if (host.get(i) == b'%' and host.get(i + 1) == b'2' and host.get(i + 2) == b'5') {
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
		b := data.get(i)
		c := b.to_int()
		var width = utf8_sequence_size(c)
		scalar := if width > 1 and i + width <= data.length() {
			data.view(i, i + width).decode_utf8()
		} else {
			null
		}

		if b < 128 {
			out.append(ascii_lower(b))
		} else if scalar != null {
			out.append_bytes(scalar.lower().chars()[0].view_bytes())
		} else {
			out.append_bytes("\u{FFFD}".view_bytes())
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
	percent UInt := data.index_of_byte(b'%', 0) or data.length()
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
		digit := host.get(i)
		if digit < b'0' or digit > b'9' { return null }

		port = port * 10 + (digit - b'0').to_uint64()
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

	if (stop >= 2 and joined.get(0) == b'[' and joined.get(stop - 1) == b']') {
		at = 1
		stop -= 1
	}

	return HostPort(at, stop, port_at)
}

// The host and port of `authority`, or null for user information, a port past 65535,
// bad escapes, or a colon in the host outside brackets.
fn read_endpoint(authority &Bytes) Endpoint? {
	if authority.index_of_byte(b'@', 0) != null { return null }

	joined := read_joined_host(authority)
	if joined == null { return null }

	split := split_host_port(joined)
	port := port_number(joined, split.port_at)
	if port == null { return null }

	name := joined.view(split.name_at, split.name_stop)
	if name.index_of_byte(b':', 0) != null and not starts_with(joined, "[") {
		return null
	}

	decoded := name.decode_utf8()
	if decoded == null { return null }

	text := lower_host(decoded)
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
	mark := raw.view(start, stop).index_of_byte(b'?', 0)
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
		slash := rest.view(2, rest.length()).index_of_byte(b'/', 0) or rest.length() - 2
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
	slash := rest.index_of_byte(b'/', 0) or rest.length()
	if rest.view(0, slash).index_of_byte(b':', 0) != null { return false }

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
	url.scheme = ascii_lower_bytes(raw.view(0, size)).decode_utf8() or ""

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
	hash := raw.index_of_byte(b'#', 0) or raw.length()
	var fragment = ""

	if hash + 1 < raw.length() {
		text := read_fragment(raw.view(hash + 1, raw.length()))
		if text == null { return null }

		fragment = text
	}

	return read_head(raw.view(0, hash), fragment)
}
