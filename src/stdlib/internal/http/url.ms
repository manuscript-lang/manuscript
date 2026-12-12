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
}

fn is_http_scheme(scheme &String) Bool {
	return scheme == "http" or scheme == "https"
}

export fn http_url_parse(text &String) HttpUrl? {
	parsed := parse_url(text)
	if not parsed.is_ok() { return null }

	u := parsed.get()
	if not is_http_scheme(u.scheme) { return null }

	return HttpUrl(url: u)
}

export fn http_url_clone(url &HttpUrl) HttpUrl {
	return HttpUrl(url: url.url.clone())
}

export fn http_url_resolve(base &HttpUrl, location &Bytes) HttpUrl? {
	text := location.decode_utf8()
	if text == null { return null }

	resolved := base.url.resolve(text)
	if not resolved.is_ok() { return null }

	u := resolved.get()
	if not is_http_scheme(u.scheme) { return null }

	return HttpUrl(url: u)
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
	if which == URL_PATH {
		return if url.url.path.is_empty() { "/" } else { url.url.path.clone() }
	}
	if which == URL_QUERY { return (url.url.query or "").clone() }

	formatted := url.url.format()
	return if formatted.is_ok() { formatted.get() } else { "" }
}

export fn http_url_text(url &HttpUrl) String {
	return http_url_part(url, URL_FULL, false)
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
