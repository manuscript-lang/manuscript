// ms: allow_effect ffi

import (
	Bytes from "@std/bytes.ms",

	NativeUrl from "@std/internal/abi.ms",
	header_ascii_lower_text from "@std/internal/http/headers.ms",
)

export URL_FULL := 0
export URL_SCHEME := 1
export URL_HOST := 2
export URL_PORT := 3
export URL_PATH := 4
export URL_QUERY := 5

extern fn ms_url_parse(text String) NativeUrl!

extern fn ms_url_resolve(base NativeUrl, location Bytes) NativeUrl!

extern fn ms_url_clone(url NativeUrl) NativeUrl

extern fn ms_url_part(url NativeUrl, part Int, default_port Bool) String

export type HttpUrl {
	raw NativeUrl
}

export fn http_url_parse(text &String) HttpUrl? {
	made := ms_url_parse(text)
	if not made.is_ok() { return null }

	return HttpUrl(raw: made.get())
}

export fn http_url_clone(url &HttpUrl) HttpUrl {
	return HttpUrl(raw: ms_url_clone(url.raw))
}

export fn http_url_resolve(base &HttpUrl, location &Bytes) HttpUrl? {
	made := ms_url_resolve(base.raw, location)
	if not made.is_ok() { return null }

	return HttpUrl(raw: made.get())
}

// One part of the URL as text, "" when absent: `which` is a `URL_*` value, and
// `default_port` fills in the scheme's port when the URL names none.
export fn http_url_part(url &HttpUrl, which Int, default_port Bool) String {
	return ms_url_part(url.raw, which, default_port)
}

export fn http_url_text(url &HttpUrl) String {
	return http_url_part(url, URL_FULL, false)
}

export fn http_url_host(url &HttpUrl) String {
	host := http_url_part(url, URL_HOST, false)
	b := host.view_bytes()
	n := b.length()

	if n >= 2 and b.get(0) == 91 and b.get(n - 1) == 93 {
		inner := b.view(1, n - 1).decode_utf8() or ""
		return header_ascii_lower_text(inner)
	}

	return header_ascii_lower_text(host)
}

export fn http_url_is_https(url &HttpUrl) Bool {
	return http_url_part(url, URL_SCHEME, false) == "https"
}

export fn http_url_same_origin(a, b &HttpUrl) Bool {
	if http_url_part(a, URL_SCHEME, false) != http_url_part(b, URL_SCHEME, false) {
		return false
	}
	if http_url_host(a) != http_url_host(b) { return false }

	return http_url_part(a, URL_PORT, true) == http_url_part(b, URL_PORT, true)
}
