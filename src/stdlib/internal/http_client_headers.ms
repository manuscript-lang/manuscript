// ms: allow_effect ffi

// Header handling of the curl-backed HTTP client: outgoing validation, the header lines
// handed to curl, and the headers a redirect carries to its next hop.

import (
	Bytes from "@std/bytes.ms",
	is_valid from "@std/data/utf8.ms",
	HttpHeaders, headers from "@std/net/http.ms",

	ascii_eq_fold,
	ascii_str_eq_fold,
	slice_bytes,
	trim_ows,
	valid_header_name from "@std/internal/http_client_util.ms",
	HttpUrl,
	http_url_host,
	http_url_is_https,
	http_url_same_origin,
	http_url_text from "@std/internal/http_url.ms",
	ip_parse from "@std/internal/net_ip.ms",
)

// The header lines handed to curl, and whether the client asked for gzip itself.
export type CurlHeaderPlan {
	lines List[String]
	add_gzip Bool
}

// Whether every header of `fields` has a valid name and valid values, and none is one
// curl sets itself.
export fn outgoing_headers_valid(fields HttpHeaders) Bool {
	for name in fields.names() {
		if not valid_header_name(name) or is_reserved_header(name) { return false }
		if not values_valid(fields, name) { return false }
	}

	return true
}

export fn build_curl_header_lines(
	fields HttpHeaders,
	decompress,
	wants_body Bool,
) CurlHeaderPlan {
	var lines = field_lines(fields)
	add_gzip := decompress and not has_header(fields, "Accept-Encoding")
	if add_gzip { lines.append("Accept-Encoding: gzip") }
	if not has_header(fields, "User-Agent") {
		lines.append("User-Agent: ms-http")
	}
	lines.append("Accept:")
	lines.append("Expect:")
	if wants_body and not has_header(fields, "Content-Type") {
		lines.append("Content-Type:")
	}
	return CurlHeaderPlan(lines: lines, add_gzip: add_gzip)
}

// The headers of the redirected request: `hop` without the ones that must not leave
// their scope. `first` is the URL of the original request and `current` the one that
// redirected to `next`.
export fn redirect_hop_headers(
	hop HttpHeaders,
	first,
	current,
	next HttpUrl,
	keep_body Bool,
) HttpHeaders {
	sub := domain_or_subdomain(http_url_host(next), http_url_host(first))
	same := http_url_same_origin(next, current)
	var out = headers()

	for name in hop.names() {
		if redirect_drops(name, keep_body, sub, same) { continue }

		copy_values(out, hop, name)
	}

	return out
}

// Adds the Referer of a redirect to `out`: the one `initial` set, or else the
// redirecting URL when both URLs share an origin. An HTTPS to HTTP hop carries none.
export fn add_referer(
	var out HttpHeaders,
	initial HttpHeaders,
	current,
	next HttpUrl,
) Void {
	if http_url_is_https(current) and not http_url_is_https(next) { return }

	exp := initial.get_all_bytes("Referer")

	if exp != null and not exp.is_empty() and not exp[0].is_empty() {
		_ignored := out.append_bytes("Referer", exp[0].clone())
	} else if http_url_same_origin(current, next) {
		_ignored := out.append("Referer", http_url_text(current))
	}
}

fn valid_header_value(value Bytes) Bool {
	for i in 0..value.length() {
		b := value.get(i).to_int()
		if (b < 32 and b != 9) or b == 127 { return false }
	}

	return is_valid(value)
}

fn is_reserved_header(name String) Bool {
	return (
		ascii_str_eq_fold(name, "Host")
		or ascii_str_eq_fold(name, "Content-Length")
		or ascii_str_eq_fold(name, "Transfer-Encoding")
	)
}

fn values_valid(fields HttpHeaders, name String) Bool {
	vals := fields.get_all_bytes(name)
	if vals == null { return true }

	for v in vals {
		if not valid_header_value(v) { return false }
	}
	return true
}

fn has_header(fields HttpHeaders, target String) Bool {
	for name in fields.names() {
		if ascii_str_eq_fold(name, target) { return true }
	}
	return false
}

fn field_lines(fields HttpHeaders) List[String] {
	var lines List[String] = []
	for name in fields.names() {
		append_field_lines(lines, fields, name)
	}
	return lines
}

fn append_field_lines(var lines List[String], fields HttpHeaders, name String) Void {
	vals := fields.get_all_bytes(name)
	if vals == null { return }

	for v in vals {
		trimmed := trim_ows(v)

		if trimmed.is_empty() {
			lines.append(f"{name};")
		} else {
			lines.append(f"{name}: {trimmed.decode_utf8() or ""}")
		}
	}
}

fn copy_values(var out HttpHeaders, hop HttpHeaders, name String) Void {
	vals := hop.get_all_bytes(name)
	if vals == null { return }

	for v in vals {
		_ignored := out.append_bytes(name, v.clone())
	}
}

fn domain_or_subdomain(sub, parent String) Bool {
	if ascii_str_eq_fold(sub, parent) { return true }
	if ip_parse(sub.view_bytes()) != null or ip_parse(parent.view_bytes()) != null {
		return false
	}

	sn := sub.view_bytes().length()
	pn := parent.view_bytes().length()
	if sn <= pn or sub.view_bytes().get(
		sn - pn - 1
	).to_int() != 46 { return false }

	tail := slice_bytes(sub.view_bytes(), sn - pn, sn)
	return ascii_eq_fold(tail, parent.view_bytes())
}

fn describes_body(name String) Bool {
	return (
		ascii_str_eq_fold(name, "Content-Type")
		or ascii_str_eq_fold(name, "Content-Encoding")
		or ascii_str_eq_fold(name, "Content-Language")
		or ascii_str_eq_fold(name, "Content-Location")
	)
}

fn is_credential(name String) Bool {
	return (
		ascii_str_eq_fold(name, "Authorization")
		or ascii_str_eq_fold(name, "Www-Authenticate")
		or ascii_str_eq_fold(name, "Cookie")
		or ascii_str_eq_fold(name, "Cookie2")
	)
}

fn is_origin_credential(name String) Bool {
	return (
		ascii_str_eq_fold(name, "Authorization")
		or ascii_str_eq_fold(name, "Cookie")
		or ascii_str_eq_fold(name, "Proxy-Authorization")
	)
}

fn redirect_drops(name String, keep_body, sub, same Bool) Bool {
	if ascii_str_eq_fold(name, "Referer") { return true }
	return (
		(not keep_body and describes_body(name))
		or (not sub and is_credential(name))
		or (not same and is_origin_credential(name))
	)
}
