// Reading the token lists of WebSocket handshake headers: a `Connection` or `Upgrade`
// line, a `Sec-WebSocket-Extensions` offer, and the whitespace around a value.

import (
	Bytes from "@std/bytes.ms",
	HttpHeaders from "@std/net/http.ms",

	header_eq_ci_range, header_token_byte from "@std/internal/http_headers.ms",
)

export fn starts_with_ci(s, prefix Bytes) Bool {
	n := prefix.length()
	if s.length() < n { return false }

	return header_eq_ci_range(s, 0, n, prefix)
}

export fn in_string_list(list List[String], value String) Bool {
	for item in list {
		if item == value { return true }
	}
	return false
}

fn is_blank_byte(b Int) Bool {
	return b == 32 or b == 9
}

export fn skip_space_at(s Bytes, start Int) Int {
	var i = start
	n := s.length()
	while i < n and is_blank_byte(s.get(i).to_int()) {
		i += 1
	}
	return i
}

fn next_token_end(s Bytes, start Int) Int {
	var i = start
	n := s.length()
	while i < n and header_token_byte(s.get(i).to_int()) {
		i += 1
	}
	return i
}

fn skip_token_or_quoted(s Bytes, start Int) Int {
	n := s.length()
	if start >= n or s.get(start).to_int() != 34 { return next_token_end(s, start) }

	var escape = false
	var i = start + 1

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
	var pos = 0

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

export fn token_list_contains(fields HttpHeaders, name, value String) Bool {
	lines := fields.get_all_bytes(name)
	if lines == null { return false }

	needle := value.view_bytes()
	for line in lines {
		if line_has_token(line, needle) { return true }
	}
	return false
}

export fn trim_ows(s Bytes) Bytes {
	n := s.length()
	start := skip_space_at(s, 0)
	var stop = n
	while stop > start and is_blank_byte(s.get(stop - 1).to_int()) {
		stop -= 1
	}
	if stop <= start { return Bytes([]) }

	return s.view(start, stop).clone()
}

export type DeflateOffer {
	found, server_no_context_takeover, client_no_context_takeover Bool
}

// One `;name[=value]` parameter of an extension: where its name is and where it ends.
type ExtensionParam {
	key_start, key_end, after Int
}

// The parameter at `pos`, which is a `;`; null when it is malformed.
fn scan_param(line Bytes, pos Int) ExtensionParam? {
	n := line.length()
	kstart := skip_space_at(line, pos + 1)
	kend := next_token_end(line, kstart)
	if kend == kstart { return null }

	var after = skip_space_at(line, kend)

	if after < n and line.get(after).to_int() == 61 {
		vstart := skip_space_at(line, after + 1)
		vend := skip_token_or_quoted(line, vstart)
		after = skip_space_at(line, vend)
	}

	if after < n and line.get(after).to_int() != 44 and line.get(after).to_int() != 59 {
		return null
	}

	return ExtensionParam(key_start: kstart, key_end: kend, after: after)
}

type ExtensionParams {
	end Int
	server_no_context_takeover, client_no_context_takeover Bool
}

// The parameters that follow an extension name from `start`; null when one is
// malformed.
fn scan_params(line Bytes, start Int) ExtensionParams? {
	n := line.length()
	var params = ExtensionParams(
		end: start, server_no_context_takeover: false, client_no_context_takeover: false
	)

	while params.end < n and line.get(params.end).to_int() == 59 {
		param := scan_param(line, params.end)
		if param == null { return null }

		key := line.view(param.key_start, param.key_end)
		if key == "server_no_context_takeover".view_bytes() {
			params.server_no_context_takeover = true
		}
		if key == "client_no_context_takeover".view_bytes() {
			params.client_no_context_takeover = true
		}
		params.end = param.after
	}

	return params
}

fn find_deflate_in_line(line Bytes, offer DeflateOffer) DeflateOffer {
	var out = offer
	n := line.length()
	var pos = 0

	while true {
		nstart := skip_space_at(line, pos)
		nend := next_token_end(line, nstart)
		if nend == nstart { return out }

		params := scan_params(line, skip_space_at(line, nend))
		if params == null { return out }

		pos = params.end
		if pos < n and line.get(pos).to_int() != 44 { return out }

		if (
			not out.found
			and line.view(nstart, nend) == "permessage-deflate".view_bytes()
		) {
			out = DeflateOffer(
				found: true,
				server_no_context_takeover: params.server_no_context_takeover,
				client_no_context_takeover: params.client_no_context_takeover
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
