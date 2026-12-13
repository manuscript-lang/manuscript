// Writing a `Url` as text, and resolving a reference against a base.

import (
	Bytes, BytesBuilder from "@std/bytes.ms",
	Url from "@std/net/url.ms",

	ascii_alnum, ascii_letter, ascii_lower_bytes from "@std/internal/text/ascii.ms",
	EscapeMode, dot_count_range, empty, escape, is_star, last_index, starts_with, sub,
	unescape, valid_encoded, valid_query from "@std/internal/url/escape.ms",
	lower_host, read_path, read_url from "@std/internal/url/read.ms",
)

// The host and port of `url` joined: the host in brackets when it holds a colon, then
// the port.
fn join_host_port(url &Url) Bytes {
	host := url.host.to_bytes()
	var joined = if host.index_of_byte(b':', 0) != null {
		"[".view_bytes().concat(host).concat("]".view_bytes())
	} else {
		host
	}
	port := url.port
	if port == null { return joined }

	return joined.concat(":".view_bytes()).concat(port.to_string().view_bytes())
}

// Whether a path can follow `host`: without a host it has to be empty or start with
// `/`.
fn rooted_or_hosted(host, path &Bytes) Bool {
	return not host.is_empty() or path.is_empty() or path.get(0) == b'/'
}

// Whether the host and port of a joined address, before any zone, hold none of the
// bytes that would end or change a URL authority.
fn valid_address(joined &Bytes) Bool {
	address := joined.view(0, joined.index_of_byte(b'%', 0) or joined.length())
	for byte in " <>\"".view_bytes().values() {
		if address.index_of_byte(byte, 0) != null { return false }
	}
	return true
}

// Whether `raw` is a non-empty valid encoding of exactly `plain` in `mode`.
fn raw_matches(raw, plain &Bytes, mode EscapeMode) Bool {
	if raw.is_empty() or not valid_encoded(raw, mode) { return false }

	decoded := unescape(raw, mode)
	return decoded != null and decoded == plain
}

// The path as written: itself when it is a valid encoding of `decoded`, else the escape
// of `decoded`.
fn written_path(path, decoded &Bytes) Bytes {
	if raw_matches(path, decoded, EscapeMode.Path) { return path.clone() }
	if is_star(decoded) { return decoded.clone() }

	return escape(decoded, EscapeMode.Path)
}

// Whether a hierarchical URL is written with `//` and an authority.
fn has_authority_head(url &Url, joined, decoded &Bytes) Bool {
	host_empty := joined.is_empty()
	if url.scheme.is_empty() and host_empty { return false }
	if url.omit_host and host_empty { return false }

	return not host_empty or not decoded.is_empty()
}

// Appends the authority and path of a hierarchical URL to `out`.
fn render_hierarchy(url &Url, joined, decoded &Bytes, var out &BytesBuilder) Void {
	has_head := has_authority_head(url, joined, decoded)

	if has_head {
		out.append(b'/')
		out.append(b'/')
		out.append_bytes(escape(joined, EscapeMode.Host))
	}

	path := written_path(url.path.view_bytes(), decoded)
	if not path.is_empty() and path.get(0) != b'/' and not joined.is_empty() {
		out.append(b'/')
	}

	// A first segment with a colon would read as a scheme, so mark it relative.
	segment := path.view(0, path.index_of_byte(b'/', 0) or path.length())

	if url.scheme.is_empty() and not has_head and segment.index_of_byte(
		b':', 0
	) != null {
		out.append(b'.')
		out.append(b'/')
	}

	out.append_bytes(path)
}

fn render(url &Url, joined, decoded &Bytes) Bytes {
	var out = BytesBuilder()

	if not url.scheme.is_empty() {
		out.append_bytes(url.scheme.view_bytes())
		out.append(b':')
	}

	render_hierarchy(url, joined, decoded, out)

	query := url.query

	if query != null {
		out.append(b'?')
		out.append_bytes(query.view_bytes())
	}

	if not url.fragment.is_empty() {
		out.append(b'#')
		out.append_bytes(escape(url.fragment.view_bytes(), EscapeMode.Fragment))
	}

	return out.build()
}

fn scheme_byte(c Int) Bool {
	return ascii_alnum(c) or c == 43 or c == 45 or c == 46
}

export fn name_byte(c Int) Bool {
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

// Whether rendering `url` is known to read back as a URL with the same scheme, without
// parsing it: a valid scheme, a plain host name, and a path that cannot be re-read as
// an authority.
fn reads_back_plain(url &Url, joined, decoded &Bytes) Bool {
	scheme := url.scheme.view_bytes()
	scheme_ok := (
		not scheme.is_empty() and ascii_letter(scheme.get(0).to_int())
		and all_bytes(scheme, false)
	)
	plain_host := not url.host.contains(":") and all_bytes(url.host.view_bytes(), true)
	rereads_path := (
		joined.is_empty()
		and (starts_with(decoded, "//") or starts_with(url.path.view_bytes(), "//"))
	)
	return scheme_ok and plain_host and not rereads_path
}

// The reference check: read what was rendered and require the same scheme and no host
// byte that would change the authority.
fn reparses(url &Url, joined, rendered &Bytes) Bool {
	parsed := read_url(rendered)
	if parsed == null or parsed.scheme.is_empty() { return false }
	if parsed.scheme.view_bytes() != ascii_lower_bytes(url.scheme.view_bytes()) {
		return false
	}

	for byte in "/@\\\r\n".view_bytes().values() {
		if joined.index_of_byte(byte, 0) != null { return false }
	}
	return true
}

// The unescaped path of `url`, or null when it cannot follow the host or is not UTF-8.
fn decoded_path(url &Url, joined &Bytes) Bytes? {
	raw := url.path.view_bytes()
	if not rooted_or_hosted(joined, raw) { return null }

	decoded := unescape(raw, EscapeMode.Segment)
	if decoded == null or decoded.decode_utf8() == null { return null }

	return decoded
}

// Whether the query and the address can be written as they are.
fn writable_text(url &Url, joined &Bytes) Bool {
	query := url.query
	if query != null and not valid_query(query.view_bytes()) { return false }

	return valid_address(joined)
}

// The text of `url` as an absolute hierarchical URL, or null for a missing or malformed
// scheme, a hostless relative path, or any component that would not read back.
export fn write_url(url &Url) Bytes? {
	joined := join_host_port(url)
	decoded := decoded_path(url, joined)
	if decoded == null or not writable_text(url, joined) { return null }

	text := render(url, joined, decoded)
	if not reads_back_plain(url, joined, decoded) and not reparses(url, joined, text) {
		return null
	}

	// A bare scheme would read as an opaque URL, so an empty hierarchical part keeps
	// `//` unless the URL was read without one.
	if joined.is_empty() and decoded.is_empty() and not url.omit_host {
		at UInt := url.scheme.length() + 1
		return sub(text, 0, at).concat(
			"//".view_bytes()
		).concat(sub(text, at, text.length()))
	}

	return text
}

// The path segments left after `.` and `..`: where each starts and ends in the path,
// and the dot count of the last segment given.
type Segments {
	starts, ends List[UInt]
	last_dots UInt
}

// The reference path made absolute against the base path.
fn joined_path(base, reference &Bytes) Bytes {
	if reference.is_empty() { return base.clone() }
	if reference.get(0) == b'/' { return reference.clone() }

	slash := last_index(base, 47)
	var keep UInt = 0
	if slash != null { keep = slash + 1 }
	return sub(base, 0, keep).concat(reference)
}

// Splits `full` at slashes and drops `.` segments, letting `..` remove the one before.
fn dot_segments(full &Bytes) Segments {
	var result = Segments(starts: [], ends: [], last_dots: 0)
	var pos UInt = 0
	var more = true

	while more {
		slash := full.index_of_byte(b'/', pos)
		more = slash != null

		seg_end := slash or full.length()
		dots := dot_count_range(full, pos, seg_end)
		result.last_dots = dots

		if dots == 2 and not result.starts.is_empty() {
			result.starts.pop()
			result.ends.pop()
		} else if dots == 0 {
			result.starts.append(pos)
			result.ends.append(seg_end)
		}

		pos = seg_end + 1
	}

	return result
}

// Joins paths: `base` and `reference` are escaped paths.
fn resolve_path(base, reference &Bytes) Bytes {
	full := joined_path(base, reference)
	if full.is_empty() { return empty() }

	segments := dot_segments(full)
	starts := segments.starts
	ends := segments.ends
	first_seg UInt := if not starts.is_empty() and ends[0] == starts[0] { 1 } else { 0 }
	var out = BytesBuilder()
	out.append(b'/')

	for i in first_seg..starts.length() {
		if i > first_seg { out.append(b'/') }
		out.append_bytes(full.view(starts[i], ends[i]))
	}

	if segments.last_dots > 0 and starts.length() > first_seg { out.append(b'/') }
	return out.build()
}

// The path of a reference with no scheme or host, joined to the base's directory; it
// also takes the base's authority, and its query and fragment when it leaves them out.
fn resolve_relative(base, r &Url, var url &Url) Bytes? {
	if r.path.is_empty() and r.query == null {
		base_query := base.query
		url.query = if base_query == null or base_query.is_empty() {
			null
		} else {
			base_query.clone()
		}
		if r.fragment.is_empty() { url.fragment = base.fragment.clone() }
	}

	url.host = base.host.clone()
	url.port = base.port

	base_decoded := unescape(base.path.view_bytes(), EscapeMode.Segment)
	if base_decoded == null { return null }

	base_path := written_path(base.path.view_bytes(), base_decoded)
	return resolve_path(base_path, r.path.view_bytes())
}

// The joined path of the reference `r`, taking what it leaves out from `base` into
// `url`.
fn reference_path(base, r &Url, var url &Url) Bytes? {
	if not r.scheme.is_empty() or not r.host.is_empty() or r.port != null {
		return resolve_path(r.path.view_bytes(), empty())
	}
	return resolve_relative(base, r, url)
}

// Resolves the reference `r` against the valid base `base`: a reference with a scheme
// or host replaces everything; any other takes the base's query, fragment, authority
// and directory where it leaves them out. Null when the joined path is malformed.
export fn resolve_url(base, r &Url) Url? {
	var url = r.clone()
	if r.scheme.is_empty() { url.scheme = base.scheme.clone() }

	path := reference_path(base, r, url)
	if path == null { return null }

	resolved := read_path(path)
	if resolved == null { return null }

	url.path = resolved
	url.host = lower_host(url.host)
	url.scheme = ascii_lower_bytes(url.scheme.view_bytes()).decode_utf8() or ""
	return url
}
