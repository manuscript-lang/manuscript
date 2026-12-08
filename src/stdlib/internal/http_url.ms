// ms: allow_effect ffi

import (
	Bytes, BytesBuilder from "@std/bytes.ms",
	CInt, CSize, CUInt, ConstPtr, Ptr, bytes_ptr, pointer_to from "@std/c.ms",

	msrt_bytes_from_ptr from "@std/internal/c_bytes.ms",
)

CURLUE_OK := 0
CURLUPART_URL := 0
CURLUPART_SCHEME := 1
CURLUPART_HOST := 5
CURLUPART_PORT := 6
CURLU_DEFAULT_PORT := 1
CURLU_PATH_AS_IS := 16

extern fn curl_url() Ptr[Void]?

extern fn curl_url_dup(u ConstPtr[Void]) Ptr[Void]?

extern fn curl_url_cleanup(u Ptr[Void]?) Void

extern fn curl_url_set(
	u Ptr[Void],
	part CInt,
	content ConstPtr[UInt8],
	flags CUInt,
) CInt

extern fn curl_url_get(
	u ConstPtr[Void],
	what CInt,
	part Ptr[Ptr[UInt8]?],
	flags CUInt,
) CInt

extern fn curl_free(ptr Ptr[UInt8]?) Void

extern fn strlen(s ConstPtr[UInt8]) CSize

fn to_cint(v Int) CInt {
	return v.to_int32() or 0
}

fn to_cuint(v Int) CUInt {
	return v.to_uint32() or 0
}

fn terminated(b Bytes) Bytes {
	var out = BytesBuilder()
	out.reserve(b.length() + 1)
	out.append_bytes(b)
	out.append(0)
	return out.build()
}

fn ascii_lower(text String) String {
	raw := text.view_bytes()
	var out = BytesBuilder()
	out.reserve(raw.length())

	for i in 0..raw.length() {
		b := raw.get(i)
		out.append(if b >= 65 and b <= 90 { b + 32 } else { b })
	}

	return out.build().decode_utf8() or ""
}

fn url_part(raw ConstPtr[Void], which, flags Int) String {
	var out Ptr[UInt8]? = null
	rc := curl_url_get(raw, to_cint(which), pointer_to(out), to_cuint(flags))
	p := out

	if rc != to_cint(CURLUE_OK) or p == null {
		if p != null { curl_free(p) }
		return ""
	}

	n UInt := strlen(p.as_const()).to_int() or 0
	text := msrt_bytes_from_ptr(p.as_const(), n).decode_utf8() or ""
	curl_free(p)
	return text
}

fn wrap_url(handle Ptr[Void]?) HttpUrl? {
	if handle == null { return null }

	scheme := url_part(handle.as_const(), CURLUPART_SCHEME, 0)

	if scheme != "http" and scheme != "https" {
		curl_url_cleanup(handle)
		return null
	}

	return HttpUrl(raw: handle)
}

export type HttpUrl {
	raw Ptr[Void]?
}

fn move HttpUrl.close() Void! {
	raw := self.raw
	self.raw = null
	if raw != null { curl_url_cleanup(raw) }
}

export fn http_url_parse(text String) HttpUrl? {
	raw_bytes := text.view_bytes()
	if raw_bytes.is_empty() or raw_bytes.index_of_byte(
		0,
		0,
	) != null { return null }

	handle := curl_url()
	if handle == null { return null }

	cstr := terminated(raw_bytes)
	rc := curl_url_set(
		handle,
		to_cint(CURLUPART_URL),
		bytes_ptr(cstr),
		to_cuint(CURLU_PATH_AS_IS),
	)

	if rc != to_cint(CURLUE_OK) {
		curl_url_cleanup(handle)
		return null
	}

	return wrap_url(handle)
}

export fn http_url_clone(url HttpUrl) HttpUrl {
	raw := url.raw
	if raw == null { return HttpUrl(raw: null) }

	return HttpUrl(raw: curl_url_dup(raw.as_const()))
}

export fn http_url_resolve(base HttpUrl, location Bytes) HttpUrl? {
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

export fn http_url_text(url HttpUrl) String {
	raw := url.raw
	if raw == null { return "" }

	return url_part(raw.as_const(), CURLUPART_URL, 0)
}

export fn http_url_host(url HttpUrl) String {
	raw := url.raw
	if raw == null { return "" }

	host := url_part(raw.as_const(), CURLUPART_HOST, 0)
	b := host.view_bytes()
	n := b.length()

	if n >= 2 and b.get(0) == 91 and b.get(n - 1) == 93 {
		inner := b.view(1, n - 1).decode_utf8() or ""
		return ascii_lower(inner)
	}

	return ascii_lower(host)
}

export fn http_url_is_https(url HttpUrl) Bool {
	raw := url.raw
	if raw == null { return false }

	return url_part(raw.as_const(), CURLUPART_SCHEME, 0) == "https"
}

export fn http_url_same_origin(a, b HttpUrl) Bool {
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
