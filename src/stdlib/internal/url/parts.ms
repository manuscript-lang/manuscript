// The parsed form of a URL, Go's url.URL over bytes, with parsing, rendering and
// reference resolution.

import (
	Bytes, BytesBuilder from "@std/bytes.ms",

	ascii_digit, ascii_letter from "@std/internal/text/ascii.ms",
	count_byte,
	dot_count_range,
	empty,
	escape,
	has_control,
	is_canonical,
	is_star,
	last_index,
	lower_ascii,
	starts_with,
	sub,
	unescape,
	valid_encoded,
	valid_optional_port,
	valid_userinfo from "@std/internal/url/escape.ms",
)

export type Parts {
	scheme, opaque, host, path, raw_path, raw_query, fragment, raw_fragment, username, password Bytes
	has_user, password_set, omit_host, force_query Bool
}

export fn new_parts() Parts {
	return Parts(
		empty(), empty(), empty(), empty(), empty(), empty(), empty(), empty(), empty(),
		empty(), false, false, false, false
	)
}

// Whether `c` may follow the first letter of a scheme, but not start one.
fn is_scheme_tail(c Int) Bool {
	return ascii_digit(c) or c == 43 or c == 45 or c == 46
}

// Go's getScheme: the length of the scheme (0 for none), or null for an empty scheme
// before `:`.
fn scheme_length(raw &Bytes) UInt? {
	if raw.is_empty() { return 0 }

	first := raw.get(0).to_int()
	if first == 58 { return null }
	if not ascii_letter(first) { return 0 }

	for i in 1..raw.length() {
		c := raw.get(i).to_int()
		if c == 58 { return i }
		if not ascii_letter(c) and not is_scheme_tail(c) { return 0 }
	}

	return 0
}

// The host with its zone unescaped by the zone rules; `close` is the index of the last
// `]`.
fn parse_bracketed_host(host &Bytes, close UInt) Bytes? {
	var i UInt = 0

	while i + 3 <= close {
		if (
			host.get(i).to_int() == 37 and host.get(i + 1).to_int() == 50
			and host.get(i + 2).to_int() == 53
		) {
			before := unescape(host.view(0, i), 2)
			zone := unescape(host.view(i, close), 3)
			after := unescape(host.view(close, host.length()), 2)
			if before == null or zone == null or after == null { return null }

			return before.concat(zone).concat(after)
		}

		i += 1
	}

	return unescape(host, 2)
}

fn parse_host(host &Bytes) Bytes? {
	if starts_with(host, "[") {
		at := last_index(host, 93)
		if at == null or not valid_optional_port(host.view(at + 1, host.length())) {
			return null
		}

		return parse_bracketed_host(host, at)
	}

	colon := last_index(host, 58)
	if colon != null and not valid_optional_port(host.view(colon, host.length())) {
		return null
	}

	return unescape(host, 2)
}

fn parse_authority(authority &Bytes, var url &Parts) Bool {
	at := last_index(authority, 64)
	var host_start UInt = 0
	if at != null { host_start = at + 1 }

	host := parse_host(authority.view(host_start, authority.length()))
	if host == null { return false }

	url.host = host
	if at == null { return true }

	userinfo := authority.view(0, at)
	if not valid_userinfo(userinfo) { return false }

	colon := userinfo.index_of_byte(58, 0)
	url.has_user = true
	url.password_set = colon != null

	name := unescape(userinfo.view(0, colon or userinfo.length()), 4)
	if name == null { return false }

	url.username = name
	if colon == null { return true }

	password := unescape(userinfo.view(colon + 1, userinfo.length()), 4)
	if password == null { return false }

	url.password = password
	return true
}

fn set_path(var url &Parts, path &Bytes) Bool {
	if is_canonical(path, 0) {
		url.path = path.clone()
		url.raw_path = empty()
		return true
	}

	decoded := unescape(path, 0)
	if decoded == null { return false }

	url.raw_path = if escape(decoded, 0) != path { path.clone() } else { empty() }
	url.path = decoded
	return true
}

fn set_fragment(var url &Parts, fragment &Bytes) Bool {
	if is_canonical(fragment, 6) {
		url.fragment = fragment.clone()
		return true
	}

	decoded := unescape(fragment, 6)
	if decoded == null { return false }

	if escape(decoded, 6) != fragment { url.raw_fragment = fragment.clone() }
	url.fragment = decoded
	return true
}

// The part after the scheme and query: the authority, then the path.
fn parse_hierarchy(rest &Bytes, var url &Parts) Bool {
	var path_start UInt = 0

	if (
		starts_with(rest, "//")
		and not (starts_with(rest, "///") and url.scheme.is_empty())
	) {
		slash := rest.view(2, rest.length()).index_of_byte(47, 0) or rest.length() - 2
		path_start = slash + 2
		if not parse_authority(rest.view(2, path_start), url) { return false }
	} else if not url.scheme.is_empty() and starts_with(rest, "/") {
		url.omit_host = true
	}

	return set_path(url, rest.view(path_start, rest.length()))
}

// Takes the query off `raw[start..]`: sets the query fields of `url` and returns where
// the rest ends. A lone trailing `?` forces an empty query.
fn split_query(raw &Bytes, start UInt, var url &Parts) UInt {
	stop := raw.length()
	lone_mark := (
		stop > start and raw.get(stop - 1).to_int() == 63
		and count_byte(raw.view(start, stop), 63) == 1
	)

	if lone_mark {
		url.force_query = true
		return stop - 1
	}

	mark := raw.view(start, stop).index_of_byte(63, 0)
	if mark == null { return stop }

	url.raw_query = sub(raw, start + mark + 1, stop)
	return start + mark
}

fn parse_inner(raw &Bytes, var url &Parts) Bool {
	if has_control(raw) { return false }

	if is_star(raw) {
		url.path = raw.clone()
		return true
	}

	size := scheme_length(raw)
	if size == null { return false }

	start := if size > 0 { size + 1 } else { 0 }
	url.scheme = lower_ascii(raw.view(0, size))

	rest := raw.view(start, split_query(raw, start, url))
	if starts_with(rest, "/") { return parse_hierarchy(rest, url) }

	if not url.scheme.is_empty() {
		url.opaque = rest.clone()
		url.omit_host = true
		return true
	}

	// A first segment with a colon would read as a scheme.
	slash := rest.index_of_byte(47, 0) or rest.length()
	if rest.view(0, slash).index_of_byte(58, 0) != null { return false }

	return parse_hierarchy(rest, url)
}

// Go's url.Parse; null when the text is malformed.
export fn parse_parts(raw &Bytes, var url &Parts) Bool {
	hash := raw.index_of_byte(35, 0) or raw.length()
	if not parse_inner(raw.view(0, hash), url) { return false }

	return (
		hash + 1 >= raw.length() or set_fragment(url, raw.view(hash + 1, raw.length()))
	)
}

fn user_text(url &Parts) Bytes {
	var out = BytesBuilder()
	out.append_bytes(escape(url.username, 4))

	if url.password_set {
		out.append(58)
		out.append_bytes(escape(url.password, 4))
	}

	return out.build()
}

// Whether `raw` is a non-empty valid encoding of exactly `plain` in `mode`.
fn raw_matches(raw, plain &Bytes, mode Int) Bool {
	if raw.is_empty() or not valid_encoded(raw, mode) { return false }

	decoded := unescape(raw, mode)
	return decoded != null and decoded == plain
}

export fn escaped_path(url &Parts) Bytes {
	if raw_matches(url.raw_path, url.path, 0) { return url.raw_path.clone() }
	if is_star(url.path) { return url.path.clone() }

	return escape(url.path, 0)
}

fn escaped_fragment(url &Parts) Bytes {
	if raw_matches(url.raw_fragment, url.fragment, 6) {
		return url.raw_fragment.clone()
	}
	return escape(url.fragment, 6)
}

// Go's URL.String.
export fn render(url &Parts) Bytes {
	var out = BytesBuilder()

	if not url.scheme.is_empty() {
		out.append_bytes(url.scheme)
		out.append(58)
	}

	if not url.opaque.is_empty() {
		out.append_bytes(url.opaque)
	} else {
		render_hierarchy(url, out)
	}

	if url.force_query or not url.raw_query.is_empty() {
		out.append(63)
		out.append_bytes(url.raw_query)
	}

	if not url.fragment.is_empty() {
		out.append(35)
		out.append_bytes(escaped_fragment(url))
	}

	return out.build()
}

// Whether a hierarchical URL is written with `//` and an authority.
fn has_authority_head(url &Parts) Bool {
	host_empty := url.host.is_empty()
	if not (not url.scheme.is_empty() or not host_empty or url.has_user) {
		return false
	}
	if url.omit_host and host_empty and not url.has_user { return false }

	return not host_empty or not url.path.is_empty() or url.has_user
}

// Appends `//`, the user information and the host of `url` to `out`.
fn write_authority(url &Parts, var out &BytesBuilder) Void {
	out.append(47)
	out.append(47)

	if url.has_user {
		out.append_bytes(user_text(url))
		out.append(64)
	}

	out.append_bytes(escape(url.host, 2))
}

// Appends the authority and path of a hierarchical URL to `out`.
fn render_hierarchy(url &Parts, var out &BytesBuilder) Void {
	has_head := has_authority_head(url)
	if has_head { write_authority(url, out) }

	path := escaped_path(url)
	if not path.is_empty() and path.get(0).to_int() != 47 and not url.host.is_empty() {
		out.append(47)
	}

	// A first segment with a colon would read as a scheme, so mark it relative.
	segment := path.view(0, path.index_of_byte(47, 0) or path.length())

	if url.scheme.is_empty() and not has_head and segment.index_of_byte(58, 0) != null {
		out.append(46)
		out.append(47)
	}

	out.append_bytes(path)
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
	if reference.get(0).to_int() == 47 { return reference.clone() }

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
		slash := full.index_of_byte(47, pos)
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

// Go's resolvePath: `base` and `reference` are escaped paths.
fn resolve_path(base, reference &Bytes) Bytes {
	full := joined_path(base, reference)
	if full.is_empty() { return empty() }

	segments := dot_segments(full)
	starts := segments.starts
	ends := segments.ends
	first_seg UInt := if not starts.is_empty() and ends[0] == starts[0] { 1 } else { 0 }
	var out = BytesBuilder()
	out.append(47)

	for i in first_seg..starts.length() {
		if i > first_seg { out.append(47) }
		out.append_bytes(full.view(starts[i], ends[i]))
	}

	if segments.last_dots > 0 and starts.length() > first_seg { out.append(47) }
	return out.build()
}

fn set_resolved(var url &Parts, base, reference &Bytes) Void {
	set_path(url, resolve_path(base, reference))
}

fn clear_authority(var url &Parts) Void {
	url.has_user = false
	url.password_set = false
	url.username = empty()
	url.password = empty()
	url.host = empty()
	url.path = empty()
}

fn copy_parts(p &Parts) Parts {
	return Parts(
		p.scheme.clone(), p.opaque.clone(), p.host.clone(), p.path.clone(),
		p.raw_path.clone(), p.raw_query.clone(), p.fragment.clone(),
		p.raw_fragment.clone(), p.username.clone(), p.password.clone(), p.has_user,
		p.password_set, p.omit_host, p.force_query
	)
}

// Go's ResolveReference.
export fn resolve_reference(base, r &Parts) Parts {
	var url = copy_parts(r)
	reference_path := escaped_path(r)
	if r.scheme.is_empty() { url.scheme = base.scheme.clone() }

	if not r.scheme.is_empty() or not r.host.is_empty() or r.has_user {
		set_resolved(url, reference_path, empty())
	} else if not r.opaque.is_empty() {
		clear_authority(url)
	} else {
		resolve_relative(url, base, r, reference_path)
	}

	return url
}

// Resolves a reference with no scheme, host or opaque part: it takes the base's query,
// fragment, authority and directory as its own where it leaves them out.
fn resolve_relative(var url &Parts, base, r &Parts, reference_path &Bytes) Void {
	if r.path.is_empty() and not r.force_query and r.raw_query.is_empty() {
		url.raw_query = base.raw_query.clone()

		if r.fragment.is_empty() {
			url.fragment = base.fragment.clone()
			url.raw_fragment = base.raw_fragment.clone()
		}
	}

	if r.path.is_empty() and not base.opaque.is_empty() {
		url.opaque = base.opaque.clone()
		clear_authority(url)
		return
	}

	url.host = base.host.clone()
	url.has_user = base.has_user
	url.password_set = base.password_set
	url.username = base.username.clone()
	url.password = base.password.clone()
	set_resolved(url, escaped_path(base), reference_path)
}
