// ms: allow_effect ffi

import (
	Bytes, BytesBuilder from "@std/bytes.ms",
	CInt, CSize, CUInt, ConstPtr, Ptr, bytes_ptr, pointer_to from "@std/c.ms",

	msrt_bytes_from_ptr from "@std/internal/c/bytes.ms",
	to_cint, to_cuint from "@std/internal/c/int.ms",
	header_ascii_lower_text from "@std/internal/http/headers.ms",
)

CURLUE_OK := 0
CURLUPART_URL := 0
CURLUPART_SCHEME := 1
export CURLUPART_HOST := 5
export CURLUPART_PORT := 6
export CURLUPART_PATH := 7
export CURLUPART_QUERY := 8
export CURLU_DEFAULT_PORT UInt := 1
CURLU_PATH_AS_IS UInt := 16

extern type CurlUrl

extern fn curl_url() Ptr[CurlUrl]?

extern fn curl_url_dup(u ConstPtr[CurlUrl]) Ptr[CurlUrl]?

extern fn curl_url_cleanup(u Ptr[CurlUrl]?) Void

extern fn curl_url_set(
	u Ptr[CurlUrl], part CInt, content ConstPtr[UInt8], flags CUInt
) CInt

extern fn curl_url_get(
	u ConstPtr[CurlUrl], what CInt, part Ptr[Ptr[UInt8]?], flags CUInt
) CInt

extern fn curl_free(ptr Ptr[UInt8]?) Void

extern fn strlen(s ConstPtr[UInt8]) CSize

fn terminated(b &Bytes) Bytes {
	var out = BytesBuilder()
	out.reserve(b.length() + 1)
	out.append_bytes(b)
	out.append(0)
	return out.build()
}

fn url_part(raw ConstPtr[CurlUrl], which Int, flags UInt) String {
	var out Ptr[UInt8]? = null
	rc := curl_url_get(raw, to_cint(which), pointer_to(out), to_cuint(flags))
	p := out

	if rc != to_cint(CURLUE_OK) or p == null {
		if p != null { curl_free(p) }
		return ""
	}

	n := strlen(p.as_const())
	text := msrt_bytes_from_ptr(p.as_const(), n).decode_utf8() or ""
	curl_free(p)
	return text
}

fn wrap_url(handle Ptr[CurlUrl]?) HttpUrl? {
	if handle == null { return null }

	scheme := url_part(handle.as_const(), CURLUPART_SCHEME, 0)

	if scheme != "http" and scheme != "https" {
		curl_url_cleanup(handle)
		return null
	}

	return HttpUrl(raw: handle)
}

export type HttpUrl {
	raw Ptr[CurlUrl]?
}

fn move HttpUrl.close() Void! {
	raw := self.raw
	self.raw = null
	if raw != null { curl_url_cleanup(raw) }
}

export fn http_url_parse(text &String) HttpUrl? {
	raw_bytes := text.view_bytes()
	if raw_bytes.is_empty() or raw_bytes.index_of_byte(0, 0) != null { return null }

	handle := curl_url()
	if handle == null { return null }

	cstr := terminated(raw_bytes)
	rc := curl_url_set(
		handle, to_cint(CURLUPART_URL), bytes_ptr(cstr), to_cuint(CURLU_PATH_AS_IS)
	)

	if rc != to_cint(CURLUE_OK) {
		curl_url_cleanup(handle)
		return null
	}

	return wrap_url(handle)
}

export fn http_url_clone(url &HttpUrl) HttpUrl {
	raw := url.raw
	if raw == null { return HttpUrl(raw: null) }

	return HttpUrl(raw: curl_url_dup(raw.as_const()))
}

export fn http_url_resolve(base &HttpUrl, location &Bytes) HttpUrl? {
	if location.index_of_byte(0, 0) != null { return null }

	base_raw := base.raw
	if base_raw == null { return null }

	handle := curl_url_dup(base_raw.as_const())
	if handle == null { return null }

	cstr := terminated(location)
	rc := curl_url_set(handle, to_cint(CURLUPART_URL), bytes_ptr(cstr), to_cuint(0))

	if rc != to_cint(CURLUE_OK) {
		curl_url_cleanup(handle)
		return null
	}

	return wrap_url(handle)
}

// One part of the URL as text, "" when absent: `which` is a `CURLUPART_*` value and
// `flags` may add `CURLU_DEFAULT_PORT`.
export fn http_url_part(url &HttpUrl, which Int, flags UInt) String {
	raw := url.raw
	if raw == null { return "" }

	return url_part(raw.as_const(), which, flags)
}

export fn http_url_text(url &HttpUrl) String {
	return http_url_part(url, CURLUPART_URL, 0)
}

export fn http_url_host(url &HttpUrl) String {
	host := http_url_part(url, CURLUPART_HOST, 0)
	b := host.view_bytes()
	n := b.length()

	if n >= 2 and b.get(0) == 91 and b.get(n - 1) == 93 {
		inner := b.view(1, n - 1).decode_utf8() or ""
		return header_ascii_lower_text(inner)
	}

	return header_ascii_lower_text(host)
}

export fn http_url_is_https(url &HttpUrl) Bool {
	return http_url_part(url, CURLUPART_SCHEME, 0) == "https"
}

export fn http_url_same_origin(a, b &HttpUrl) Bool {
	ar := a.raw
	br := b.raw
	if ar == null or br == null { return false }

	sa := url_part(ar.as_const(), CURLUPART_SCHEME, 0)
	sb := url_part(br.as_const(), CURLUPART_SCHEME, 0)
	if sa != sb { return false }
	if http_url_host(a) != http_url_host(b) { return false }

	pa := url_part(ar.as_const(), CURLUPART_PORT, CURLU_DEFAULT_PORT)
	pb := url_part(br.as_const(), CURLUPART_PORT, CURLU_DEFAULT_PORT)
	return pa == pb
}
