// ms: allow_effect ffi

// Scanning of the header values a WebSocket handshake reads: token lists, the
// `permessage-deflate` offer, subprotocol lists, and origins.

import (
	Bytes from "@std/bytes.ms",
	HttpHeaders from "@std/net/http.ms",

	header_eq_ci,
	header_eq_ci_range,
	header_token_byte from "@std/internal/http_headers.ms",
)

AUTHORITY_PUNCT := "!$%&'()*+,-.:;=[]_~"

export fn starts_with_ci(s, prefix Bytes) Bool {
	n := prefix.length()
	if s.length() < n { return false }

	return header_eq_ci_range(s, 0, n, prefix)
}

fn is_alnum_byte(b Int) Bool {
	return (b >= 48 and b <= 57) or (b >= 65 and b <= 90) or (b >= 97 and b <= 122)
}

fn is_authority_byte(b Int) Bool {
	if is_alnum_byte(b) { return true }
	return AUTHORITY_PUNCT.view_bytes().index_of_byte(b.to_uint8() or 0) != null
}

fn valid_authority(value Bytes) Bool {
	var i UInt = 0
	n := value.length()

	while i < n {
		if not is_authority_byte(value.get(i).to_int()) { return false }

		i += 1
	}

	return true
}

fn is_base64_byte(b Int) Bool {
	return is_alnum_byte(b) or b == 43 or b == 47
}

// Whether `text` is the Base64 text of 16 bytes.
export fn valid_challenge_key(text Bytes) Bool {
	if text.length() != 24 { return false }
	if text.get(22).to_int() != 61 or text.get(23).to_int() != 61 { return false }

	var i UInt = 0

	while i < 22 {
		if not is_base64_byte(text.get(i).to_int()) { return false }

		i += 1
	}

	return true
}

export fn skip_space_at(s Bytes, start UInt) UInt {
	var i UInt = start
	n := s.length()
	while i < n and (s.get(i).to_int() == 32 or s.get(i).to_int() == 9) {
		i += 1
	}
	return i
}

fn next_token_end(s Bytes, start UInt) UInt {
	var i UInt = start
	n := s.length()
	while i < n and header_token_byte(s.get(i).to_int()) {
		i += 1
	}
	return i
}

fn skip_token_or_quoted(s Bytes, start UInt) UInt {
	n := s.length()
	if start >= n or s.get(start).to_int() != 34 { return next_token_end(s, start) }

	var escape = false
	var i UInt = start + 1

	while i < n {
		b := s.get(i).to_int()

		if escape {
			escape = false
		} else if b == 92 {
			escape = true
		} else if b == 34 {
			return i + 1
		}

		i += 1
	}

	return n
}

fn line_has_token(line, value Bytes) Bool {
	n := line.length()
	var pos UInt = 0

	while true {
		tstart := skip_space_at(line, pos)
		tend := next_token_end(line, tstart)
		pos = skip_space_at(line, tend)
		if tend == tstart or (pos < n and line.get(pos).to_int() != 44) {
			return false
		}
		if header_eq_ci_range(line, tstart, tend - tstart, value) { return true }
		if pos >= n { return false }

		pos += 1
	}
}

// Whether any `name` header line lists the token `value`.
export fn token_list_contains(fields HttpHeaders, name, value String) Bool {
	lines := fields.get_all_bytes(name)
	if lines == null { return false }

	needle := value.view_bytes()
	for line in lines {
		if line_has_token(line, needle) { return true }
	}
	return false
}

export type DeflateOffer {
	found, server_no_context_takeover, client_no_context_takeover Bool
}

// The parameters of one extension: where they end and which takeover flags they set.
type ExtensionParams {
	ok Bool
	end UInt
	server_flag, client_flag Bool
}

fn bad_params() ExtensionParams {
	return ExtensionParams(ok: false, end: 0, server_flag: false, client_flag: false)
}

// The end of the parameter whose name ends at `kend`, past its value if it has one.
fn param_end(line Bytes, kend UInt) UInt {
	after := skip_space_at(line, kend)
	if after >= line.length() or line.get(after).to_int() != 61 { return after }

	vstart := skip_space_at(line, after + 1)
	return skip_space_at(line, skip_token_or_quoted(line, vstart))
}

fn param_terminated(line Bytes, after UInt) Bool {
	if after >= line.length() { return true }

	b := line.get(after).to_int()
	return b == 44 or b == 59
}

// Reads the `;`-separated parameters that start at `start`.
fn scan_params(line Bytes, start UInt) ExtensionParams {
	var pos UInt = start
	var srv = false
	var cli = false

	while pos < line.length() and line.get(pos).to_int() == 59 {
		kstart := skip_space_at(line, pos + 1)
		kend := next_token_end(line, kstart)
		if kend == kstart { return bad_params() }

		after := param_end(line, kend)
		if not param_terminated(line, after) { return bad_params() }

		key := line.view(kstart, kend)
		if key == "server_no_context_takeover".view_bytes() { srv = true }
		if key == "client_no_context_takeover".view_bytes() { cli = true }
		pos = after
	}

	return ExtensionParams(ok: true, end: pos, server_flag: srv, client_flag: cli)
}

fn find_deflate_in_line(line Bytes, offer DeflateOffer) DeflateOffer {
	var out = offer
	n := line.length()
	var pos UInt = 0

	while true {
		nstart := skip_space_at(line, pos)
		nend := next_token_end(line, nstart)
		if nend == nstart { return out }

		params := scan_params(line, skip_space_at(line, nend))
		if not params.ok { return out }

		pos = params.end
		if pos < n and line.get(pos).to_int() != 44 { return out }

		if (
			not out.found
			and line.view(nstart, nend) == "permessage-deflate".view_bytes()
		) {
			out = DeflateOffer(
				found: true, server_no_context_takeover: params.server_flag,
				client_no_context_takeover: params.client_flag
			)
		}
		if pos >= n { return out }

		pos += 1
	}
}

export fn find_deflate(fields HttpHeaders) DeflateOffer {
	var offer = DeflateOffer(
		found: false, server_no_context_takeover: false,
		client_no_context_takeover: false
	)
	lines := fields.get_all_bytes("Sec-WebSocket-Extensions")
	if lines == null { return offer }

	for line in lines {
		offer = find_deflate_in_line(line, offer)
	}
	return offer
}

export fn trim_ows(s Bytes) Bytes {
	n := s.length()
	start := skip_space_at(s, 0)
	var stop UInt = n
	while (
		stop > start
		and (s.get(stop - 1).to_int() == 32 or s.get(stop - 1).to_int() == 9)
	) {
		stop -= 1
	}
	if stop <= start { return Bytes([]) }

	return s.view(start, stop).clone()
}

// Whether the comma-separated `line` lists `want` as one of its items.
fn comma_list_has(line, want Bytes) Bool {
	n := line.length()
	var start UInt = 0
	var j UInt = 0

	while j <= n {
		if j == n or line.get(j).to_int() == 44 {
			if trim_ows(line.view(start, j).clone()) == want { return true }

			start = j + 1
		}

		j += 1
	}

	return false
}

// The first offered subprotocol the peer's header lists, or empty.
export fn select_subprotocol(fields HttpHeaders, offered List[String]) String {
	lines := fields.get_all_bytes("Sec-WebSocket-Protocol")
	if lines == null or lines.is_empty() { return "" }

	line := trim_ows(lines[0])
	if line.length() == 0 { return "" }

	for proto in offered {
		if comma_list_has(line, proto.view_bytes()) { return proto.clone() }
	}
	return ""
}

export fn in_string_list(list List[String], value String) Bool {
	for item in list {
		if item == value { return true }
	}
	return false
}

fn http_scheme(scheme Bytes) Bool {
	return header_eq_ci(scheme, "http") or header_eq_ci(scheme, "https")
}

fn origin_matches(origin Bytes, host String, tls Bool, allowed List[String]) Bool {
	sep := origin.index_of("://".to_bytes())
	if sep == null { return false }

	scheme := origin.view(0, sep)
	if not http_scheme(scheme) { return false }

	authority := origin.view(sep + 3, origin.length())
	if authority.is_empty() or not valid_authority(authority) { return false }
	if in_string_list(allowed, origin.decode_utf8() or "") { return true }
	if not allowed.is_empty() { return false }

	expected_scheme := if tls { "https" } else { "http" }
	return header_eq_ci(scheme, expected_scheme) and header_eq_ci(authority, host)
}

// Whether the request's `Origin` is allowed: absent, listed, or the server's own.
export fn origin_allowed(
	fields HttpHeaders, host String, tls Bool, allowed List[String]
) Bool {
	origins := fields.get_all_bytes("Origin")
	if origins == null or origins.is_empty() { return true }

	origin := origins[0]
	if origin.is_empty() { return true }

	return origin_matches(origin, host, tls, allowed)
}
