import (
	Bytes, BytesBuilder from "@std/bytes.ms",
	panic from "@std/core.ms",
	JsonValue from "@std/data/json.ms",

	ascii_alnum, hex_upper_char, hex_value from "@std/internal/text/ascii.ms",
	EscapeMode, empty, escape, unescape from "@std/internal/url/escape.ms",
	read_url from "@std/internal/url/read.ms",
	resolve_url, write_url from "@std/internal/url/write.ms",
)

// `parse_url(text)?` turns text into a `Url`; `url.format()?` turns it back. The fields
// are the accessors: `scheme`, `host`, `port`, `path`, `query` and `fragment`.
// `url.query_entries()?` decodes the query and `url.with_query(entries)` replaces it.
// `url.resolve(reference)?` joins a relative link. The language has no static methods and
// only core may add methods to `String`, so the entry point is a function named for the
// type, like `parse_ip`.
//
// URLs follow RFC 3986, not the WHATWG URL Standard that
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
fn Url.query_entries(max_entries UInt?) List[QueryEntry]! {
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
	text := write_url(self)
	if text == null { return invalid_input() }

	return text_of(text)
}

// Resolves a relative reference against this base URL.
fn Url.resolve(reference &String) Url! {
	if write_url(self) == null { return invalid_input() }

	parsed := read_url(reference.view_bytes())
	if parsed == null { return invalid_data() }

	resolved := resolve_url(self, parsed)
	if resolved == null { return invalid_data() }

	return ok(resolved)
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
	key := unescape(data.view(start, split), EscapeMode.Query)
	if key == null { return null }

	value := if split < stop {
		unescape(data.view(split + 1, stop), EscapeMode.Query)
	} else {
		empty()
	}
	if value == null { return null }

	key_text := key.decode_utf8()
	value_text := value.decode_utf8()
	if key_text == null or value_text == null { return null }

	return QueryEntry(key_text, value_text)
}

// Decodes one percent-encoded URL component. `+` is not treated as a space.
export fn decode_component(text &String) String! {
	if not text.contains("%") { return ok(text.clone()) }

	data := text.view_bytes()
	var out = BytesBuilder()
	var i UInt = 0

	while i < data.length() {
		byte := data.get(i)

		if byte != b'%' {
			out.append(byte)
			i += 1
			continue
		}

		if i + 2 >= data.length() { return invalid_data() }

		high := hex_value(data.get(i + 1).to_int())
		low := hex_value(data.get(i + 2).to_int())
		if high < 0 or low < 0 { return invalid_data() }

		out.append((high * 16 + low).to_uint8_wrapping())
		i += 3
	}

	return text_of(out.build())
}

fn name_byte(c Int) Bool {
	return ascii_alnum(c) or c == 45 or c == 46 or c == 95 or c == 126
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

		out.append(b'%')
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
			out.append(b'&')
		}
		out.append_bytes(escape(entries[index].key.view_bytes(), EscapeMode.Query))
		out.append(b'=')
		out.append_bytes(escape(entries[index].value.view_bytes(), EscapeMode.Query))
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
	url := read_url(text.view_bytes())
	if url == null or url.scheme.is_empty() { return invalid_data() }

	return ok(url)
}

// Parses a query string, preserving duplicate keys and their input order.
export fn parse_query(text &String, max_entries UInt?) List[QueryEntry]! {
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
