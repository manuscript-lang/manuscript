import (
	Bytes, BytesBuilder from "@std/bytes.ms",
	panic from "@std/core.ms",
	JsonValue from "@std/data/json.ms",

	ascii_alnum,
	ascii_letter,
	ascii_lower,
	hex_upper_char,
	hex_value from "@std/internal/text/ascii.ms",
	utf8_sequence_size from "@std/internal/text/utf8.ms",
	empty,
	escape,
	last_index,
	lower_ascii,
	starts_with,
	sub,
	unescape,
	valid_optional_port,
	valid_query from "@std/internal/url/escape.ms",
	Parts,
	escaped_path,
	new_parts,
	parse_parts,
	render,
	resolve_reference from "@std/internal/url/parts.ms",
)

// `parse_url(text)?` turns text into a `Url`; `url.format()?` turns it back. The fields
// are the accessors: `scheme`, `host`, `port`, `path`, `query` and `fragment`.
// `url.query_entries()?` decodes the query and `url.with_query(entries)` replaces it.
// `url.resolve(reference)?` joins a relative link. The language has no static methods and
// only core may add methods to `String`, so the entry point is a function named for the
// type, like `parse_ip`.
//
// URLs follow RFC 3986 as Go's `net/url` reads it, not the WHATWG URL Standard that
// browsers implement: there is no IDNA, IPv4 canonicalization or default-port removal.
// A parsed `Url` is an absolute hierarchical URL with a scheme. User information and
// opaque URLs (`mailto:x`) are rejected. A semicolon in a query is ordinary text, never
// a separator.

// One decoded key and value in a URL query string.
export type QueryEntry {
	// Decoded query key; duplicate keys retain separate entries in input order.
	key String
	// Decoded query value; a bare key has an empty value and plus decodes as a space.
	value String
}

// Parsed URL components. A missing port is represented by `null`.
export type Url {
	// URL scheme, lowercased during parsing; native parse rejects missing schemes and
	// opaque URLs.
	scheme String
	// Lowercased hostname, excluding the port and IPv6 brackets; an IPv6 zone
	// identifier keeps its case. User information is rejected.
	host String
	// Escaped path text, retaining escaped separators; format validates its percent
	// escapes and UTF-8.
	path String
	// Decoded fragment contents without the leading hash mark.
	fragment String
	// Encoded query contents without the leading question mark, or null when the URL
	// has no query; `http://a/b?` has an empty one. parse_query decodes individual
	// entries.
	query String?
	// Explicit numeric port in 0..65535, or null when the input has no port.
	port UInt16?
	// True when the URL was written without `//`, as in `mailto:?subject=hi`; format
	// then omits the empty authority, so the text round-trips.
	omit_host Bool = false
}

// Decodes the query into entries in input order; a URL with no query has none. Fails
// with EBADMSG on bad percent escapes and EOVERFLOW past `max_entries`.
fn Url.query_entries(max_entries UInt? = null) List[QueryEntry]! {
	query := self.query
	if query == null { return ok(List[QueryEntry]()) }

	return parse_query(query, max_entries)
}

// A copy of the URL whose query is `entries` encoded; no entries remove the query.
fn Url.with_query(entries &List[QueryEntry]) Url {
	var copy = self.clone()
	copy.query = if entries.is_empty() { null } else { format_query(entries) }
	return copy
}

// Writes the formatted URL as a JSON string; components `format` rejects fault.
fn Url.to_json() JsonValue {
	text := self.format().get_or_else(cause => panic(f"Url.to_json: {cause.message}"))
	return JsonValue.StringValue(text)
}

// Formats URL components as an absolute hierarchical URL. Missing or malformed schemes
// and hostless relative paths return EINVAL, as do other invalid components.
fn Url.format() String! {
	var parts = new_parts()
	text := go_url(self, parts)
	if text == null { return invalid_input() }

	// A bare scheme would read as an opaque URL, so an empty hierarchical part keeps
	// `//` unless the URL was read without one.
	if parts.host.is_empty() and parts.path.is_empty() and not parts.omit_host {
		at UInt := parts.scheme.length() + 1
		return text_of(
			sub(text, 0, at).concat("//".to_bytes()).concat(
				sub(text, at, text.length())
			)
		)
	}

	return text_of(text)
}

// Resolves a relative reference against this base URL.
fn Url.resolve(reference &String) Url! {
	var built = new_parts()
	if go_url(self, built) == null { return invalid_input() }

	var parsed = new_parts()
	if not parse_parts(reference.view_bytes(), parsed) or parsed.has_user {
		return invalid_data()
	}

	return components(resolve_reference(built, parsed))
}

fn invalid_data[T]() T! {
	return error(Error("URL: invalid data", kind: "EBADMSG"))
}

fn invalid_input[T]() T! {
	return error(Error("URL: invalid input", kind: "EINVAL"))
}

fn text_of(data &Bytes) String! {
	text := data.decode_utf8()
	if text == null { return invalid_data() }

	return ok(text)
}

// One `key=value` part of a query as a decoded entry, or null when it is malformed.
fn query_entry(data &Bytes, start, stop UInt) QueryEntry? {
	found UInt := data.index_of_byte(61, start) or stop
	split := if found < stop { found } else { stop }
	key := unescape(data.view(start, split), 5)
	if key == null { return null }

	value := if split < stop { unescape(data.view(split + 1, stop), 5) } else { empty() }
	if value == null { return null }

	key_text := key.decode_utf8()
	value_text := value.decode_utf8()
	if key_text == null or value_text == null { return null }

	return QueryEntry(key_text, value_text)
}

type HostPort {
	name_at, name_stop, port_at UInt
}

fn split_host_port(host_port &Bytes) HostPort {
	size UInt := host_port.length()
	var stop UInt = size
	var port_at UInt = size
	colon := last_index(host_port, 58)

	if colon != null and valid_optional_port(host_port.view(colon, size)) {
		port_at = colon + 1
		stop = colon
	}

	var at UInt = 0

	if (
		stop >= 2 and host_port.get(0).to_int() == 91
		and host_port.get(stop - 1).to_int() == 93
	) {
		at = 1
		stop -= 1
	}

	return HostPort(at, stop, port_at)
}

// Go's strings.ToLower for text that may hold invalid UTF-8: each bad byte becomes
// U+FFFD, and each scalar takes its first lowercase scalar.
fn go_lower(data &Bytes) Bytes {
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
			out.append(ascii_lower(c).to_uint8() or 0)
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
fn go_lower_host(host &Bytes) Bytes {
	percent UInt := host.index_of_byte(37, 0) or host.length()
	return go_lower(sub(host, 0, percent)).concat(sub(host, percent, host.length()))
}

// The record for `parts`, or EBADMSG for user information, an opaque URL, no scheme, a
// bad port or bad text.
fn components(parts &Parts) Url! {
	split := split_host_port(parts.host)
	port := check_parts(parts, split)?
	name := parts.host.view(split.name_at, split.name_stop)
	path := text_of(escaped_path(parts))?
	fragment := text_of(parts.fragment)?
	host := text_of(go_lower_host(name))?
	scheme := text_of(lower_ascii(parts.scheme))?
	var query String? = null
	if parts.force_query or not parts.raw_query.is_empty() {
		query = text_of(parts.raw_query)?
	}

	var number UInt16? = null
	if split.port_at < parts.host.length() { number = port }
	return ok(Url(scheme, host, path, fragment, query, number, parts.omit_host))
}

// Checks that `parts` can be a record and returns its port number: no user information,
// opaque part or missing scheme, a port in range, UTF-8 path text, a valid query, and a
// colon in the host only inside brackets.
fn check_parts(parts &Parts, split &HostPort) UInt16! {
	if parts.has_user or not parts.opaque.is_empty() or parts.scheme.is_empty() {
		return invalid_data()
	}

	port := port_number(parts.host, split.port_at)?
	if parts.path.decode_utf8() == null or not valid_query(parts.raw_query) {
		return invalid_data()
	}

	name := parts.host.view(split.name_at, split.name_stop)
	if name.index_of_byte(58, 0) != null and not starts_with(parts.host, "[") {
		return invalid_data()
	}

	return ok(port)
}

// The port in the digits `host[from..]`, or EBADMSG when it passes 65535.
fn port_number(host &Bytes, from UInt) UInt16! {
	var port UInt = 0

	for i in from..host.length() {
		digit := host.get(i).to_uint64()
		if digit < 48 or digit > 57 { return invalid_data() }

		port = port * 10 + (digit - 48)
		if port > 65535 { return invalid_data() }
	}

	return ok((port.to_int() or 0).to_uint16() or 0)
}

// The `Parts` of a record once its cheap checks pass (Go's JoinHostPort, path unescape,
// query and host validity); null rejects it.
fn build_parts(v &Url, var url &Parts) Bool {
	joined := join_host_port(v)
	raw := v.path.to_bytes()
	if not rooted_or_hosted(joined, raw) { return false }

	path := unescape(raw, 1)
	if path == null or path.decode_utf8() == null { return false }

	query := (v.query or "").to_bytes()
	if not valid_query(query) or not valid_address(joined) { return false }

	url.scheme = v.scheme.to_bytes()
	url.host = joined
	url.path = path
	url.raw_path = raw
	url.force_query = v.query != null and query.is_empty()
	url.raw_query = query
	url.fragment = v.fragment.to_bytes()
	url.omit_host = v.omit_host
	return true
}

// Whether a path can follow `host`: without a host it has to be empty or start with
// `/`.
fn rooted_or_hosted(host, path &Bytes) Bool {
	return not host.is_empty() or path.is_empty() or path.get(0).to_int() == 47
}

// Go's JoinHostPort for a record: the host in brackets when it holds a colon, then the
// port.
fn join_host_port(v &Url) Bytes {
	host := v.host.to_bytes()
	var joined = if host.index_of_byte(58, 0) != null {
		"[".to_bytes().concat(host).concat("]".to_bytes())
	} else {
		host
	}
	port := v.port
	if port == null { return joined }

	return joined.concat(":".to_bytes()).concat(port.to_string().to_bytes())
}

// Whether the host and port of a joined address, before any zone, hold none of the
// bytes that would end or change a URL authority.
fn valid_address(joined &Bytes) Bool {
	address := joined.view(0, joined.index_of_byte(37, 0) or joined.length())
	for byte in " <>\"".view_bytes().values() {
		if address.index_of_byte(byte, 0) != null { return false }
	}
	return true
}

fn scheme_byte(c Int) Bool {
	return ascii_alnum(c) or c == 43 or c == 45 or c == 46
}

fn name_byte(c Int) Bool {
	return ascii_alnum(c) or c == 45 or c == 46 or c == 95 or c == 126
}

// Whether every byte of `data` is a scheme byte (`name` false) or a plain host-name
// byte (`name` true).
fn all_bytes(data &Bytes, name Bool) Bool {
	for i in 0..data.length() {
		c := data.get(i).to_int()
		if not (if name { name_byte(c) } else { scheme_byte(c) }) { return false }
	}

	return true
}

// Whether rendering `u` is known to read back as a URL with the same scheme and no user
// information, without parsing it: a valid scheme, a plain host name, and a path that
// cannot be re-read as an authority.
fn reads_back_plain(u &Parts) Bool {
	scheme_ok := (
		not u.scheme.is_empty() and ascii_letter(u.scheme.get(0).to_int())
		and all_bytes(u.scheme, false)
	)
	split := split_host_port(u.host)
	host_at := split.name_at
	host_stop := split.name_stop
	plain_host := (
		not starts_with(u.host, "[")
		and all_bytes(u.host.view(host_at, host_stop), true)
	)
	rereads_path := (
		u.host.is_empty()
		and (starts_with(u.path, "//") or starts_with(u.raw_path, "//"))
	)
	return scheme_ok and plain_host and not rereads_path
}

// The reference check: parse what was rendered and require a hierarchical URL with the
// same scheme, no user information and no host byte that would change the authority.
fn reparses(u &Parts, rendered &Bytes) Bool {
	var parsed = new_parts()
	if not parse_parts(rendered, parsed) { return false }
	if parsed.scheme.is_empty() or lower_ascii(parsed.scheme) != lower_ascii(u.scheme) {
		return false
	}
	if not parsed.opaque.is_empty() or parsed.has_user { return false }

	for byte in "/@\\\r\n".view_bytes().values() {
		if u.host.index_of_byte(byte, 0) != null { return false }
	}
	return true
}

// Rebuilds a URL from `v` into `parts` and returns its text, rejecting anything that
// would not parse back.
fn go_url(v &Url, var parts &Parts) Bytes? {
	if not build_parts(v, parts) { return null }

	text := render(parts)
	if not reads_back_plain(parts) and not reparses(parts, text) { return null }

	return text
}

// Decodes one percent-encoded URL component. `+` is not treated as a space.
export fn decode_component(text &String) String! {
	if not text.contains("%") { return ok(text.clone()) }

	data := text.view_bytes()
	var out = BytesBuilder()
	var i UInt = 0

	while i < data.length() {
		byte := data.get(i)

		if byte != 37 {
			out.append(byte)
			i += 1
			continue
		}

		if i + 2 >= data.length() { return invalid_data() }

		high := hex_value(data.get(i + 1).to_int())
		low := hex_value(data.get(i + 2).to_int())
		if high < 0 or low < 0 { return invalid_data() }

		out.append((high * 16 + low).to_uint8() or 0)
		i += 3
	}

	return text_of(out.build())
}

// Percent-encodes one URL component using UTF-8 bytes.
//
// <!-- manuscript-example: {"mode":"fragment","given":[]} -->
// ```manuscript
// import encode_component from "@std/net/url.ms"
//
// print(encode_component("a b&c"))  // a%20b%26c
// ```
export fn encode_component(text &String) String {
	data := text.view_bytes()
	var first UInt = 0
	while first < data.length() and name_byte(data.get(first).to_int()) {
		first += 1
	}
	if first == data.length() { return text.clone() }

	var out = BytesBuilder()
	out.append_bytes(data.view(0, first))

	for i in first..data.length() {
		byte := data.get(i)
		c := byte.to_int()

		if name_byte(c) {
			out.append(byte)
			continue
		}

		out.append(37)
		out.append(hex_upper_char(c / 16))
		out.append(hex_upper_char(c % 16))
	}

	return out.build().decode_utf8() or ""
}

// Encodes query entries as a query string.
export fn format_query(entries &List[QueryEntry]) String {
	var out = BytesBuilder()

	for index in 0..entries.length() {
		if index > 0 {
			out.append(38)
		}
		out.append_bytes(escape(entries[index].key.view_bytes(), 5))
		out.append(61)
		out.append_bytes(escape(entries[index].value.view_bytes(), 5))
	}

	return out.build().decode_utf8() or ""
}

// Parses an absolute URL into its components: `parse_url("https://a.b/c?d=1")?`.
//
// <!-- manuscript-example: {"mode":"fragment","given":[]} -->
// ```manuscript
// import parse_url from "@std/net/url.ms"
//
// url := parse_url("https://example.com:8080/a/b?x=1#top")?
// print(url.host)  // example.com
// print(url.path)  // /a/b
// ```
export fn parse_url(text &String) Url! {
	var parts = new_parts()
	if (
		not parse_parts(text.view_bytes(), parts) or parts.scheme.is_empty()
		or parts.has_user
	) {
		return invalid_data()
	}

	return components(parts)
}

// Parses a query string, preserving duplicate keys and their input order.
export fn parse_query(text &String, max_entries UInt? = null) List[QueryEntry]! {
	limit := max_entries
	data := text.view_bytes()
	var entries = List[QueryEntry]()
	var start UInt = 0

	while start < data.length() {
		stop UInt := data.index_of_byte(38, start) or data.length()

		if stop > start {
			if limit != null and entries.length() >= limit {
				return error(Error("URL: limit exceeded", kind: "EOVERFLOW"))
			}

			entry := query_entry(data, start, stop)
			if entry == null { return invalid_data() }

			entries.append(entry)
		}

		start = stop + 1
	}

	return ok(entries)
}
