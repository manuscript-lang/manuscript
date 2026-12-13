import (
	Bytes from "@std/bytes.ms",
	Url, parse_url from "@std/net/url.ms",

	header_ascii_lower_text from "@std/internal/http/headers.ms",
)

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
	return header_ascii_lower_text(url.url.host)
}

export fn http_url_is_https(url &HttpUrl) Bool {
	return url.url.scheme == "https"
}

export fn http_url_same_origin(a, b &HttpUrl) Bool {
	if a.url.scheme != b.url.scheme { return false }
	if http_url_host(a) != http_url_host(b) { return false }

	return http_url_part(a, URL_PORT, true) == http_url_part(b, URL_PORT, true)
}
