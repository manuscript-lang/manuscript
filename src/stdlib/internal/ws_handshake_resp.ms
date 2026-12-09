// ms: allow_effect ffi

// A client's reading of the server's handshake response: the head parser and the check
// that the response accepts the upgrade.

import (
	Bytes from "@std/bytes.ms",
	HttpHeaders, headers from "@std/net/http.ms",

	header_valid_name, header_valid_text from "@std/internal/http_headers.ms",
	ws_accept_key from "@std/internal/ws_handshake.ms",
	find_deflate,
	in_string_list,
	token_list_contains,
	trim_ows from "@std/internal/ws_tokens.ms",
)

export type ParsedHead {
	kind, status Int
	fields HttpHeaders
	used Int
}

fn find_crlf(buf Bytes, start Int) Int? {
	n := buf.length()
	var i = start

	while i + 1 < n {
		if buf.get(i).to_int() == 13 and buf.get(i + 1).to_int() == 10 { return i }

		i += 1
	}

	return null
}

fn parse_status_line(line Bytes) Int? {
	if (
		line.length() < 12 or line.view(0, 7) != "HTTP/1.".view_bytes()
		or line.get(8).to_int() != 32
	) {
		return null
	}

	var value = 0
	var i = 9

	while i < 12 {
		b := line.get(i).to_int()
		if b < 48 or b > 57 { return null }

		value = value * 10 + (b - 48)
		i += 1
	}

	if line.length() > 12 and line.get(12).to_int() != 32 { return null }

	return value
}

fn malformed_head() ParsedHead {
	return ParsedHead(kind: 2, status: 0, fields: headers(), used: 0)
}

// Adds the header `line` to `parsed`; false when it is malformed.
fn add_header_line(var parsed HttpHeaders, line Bytes) Bool {
	first_b := line.get(0).to_int()
	if first_b == 32 or first_b == 9 { return false }

	colon := line.index_of_byte(58)
	if colon == null { return false }

	name_bytes := line.view(0, colon)
	if not header_valid_name(name_bytes) { return false }

	val_bytes := trim_ows(line.view(colon + 1, line.length()).clone())
	if not header_valid_text(val_bytes) { return false }

	name_str := name_bytes.decode_utf8() or ""
	return not parsed.append_bytes(name_str, val_bytes).is_error()
}

export fn ws_parse_response_head(buf Bytes, limit Int) ParsedHead {
	first_crlf := find_crlf(buf, 0)
	if first_crlf == null {
		return ParsedHead(
			kind: if buf.length() > limit { 2 } else { 0 }, status: 0,
			fields: headers(), used: 0
		)
	}

	status := parse_status_line(buf.view(0, first_crlf))
	if status == null { return malformed_head() }

	var parsed = headers()
	var pos = first_crlf + 2

	while true {
		crlf := find_crlf(buf, pos)
		if crlf == null { break }
		if crlf == pos {
			return ParsedHead(kind: 1, status: status, fields: parsed, used: crlf + 2)
		}

		line := buf.view(pos, crlf)
		pos = crlf + 2
		if not add_header_line(parsed, line) { return malformed_head() }
	}

	return ParsedHead(
		kind: if buf.length() > limit { 2 } else { 0 }, status: 0, fields: headers(),
		used: 0
	)
}

export type WsCheckOutcome {
	code Int
	subprotocol, message String
	compress Bool
}

// The first value of the header `name`, or empty bytes.
fn first_value(fields HttpHeaders, name String) Bytes {
	vals := fields.get_all_bytes(name)
	if vals == null or vals.is_empty() { return Bytes([]) }

	return vals[0].clone()
}

fn bad_handshake() WsCheckOutcome {
	return WsCheckOutcome(
		code: 1, subprotocol: "", message: "websocket: bad handshake", compress: false
	)
}

fn upgrade_accepted(status Int, fields HttpHeaders) Bool {
	return (
		status == 101 and token_list_contains(fields, "Upgrade", "websocket")
		and token_list_contains(fields, "Connection", "upgrade")
	)
}

export fn ws_check_response(
	status Int, fields HttpHeaders, key String, offered List[String]
) WsCheckOutcome {
	accept := first_value(fields, "Sec-WebSocket-Accept")
	protocol := first_value(fields, "Sec-WebSocket-Protocol").decode_utf8() or ""
	expected := ws_accept_key(key.view_bytes()).to_bytes()
	good := (
		upgrade_accepted(status, fields) and accept == expected
		and (protocol.is_empty() or in_string_list(offered, protocol))
	)
	if not good { return bad_handshake() }

	offer := find_deflate(fields)
	if (
		offer.found
		and not (offer.server_no_context_takeover and offer.client_no_context_takeover)
	) {
		return WsCheckOutcome(
			code: 2, subprotocol: "",
			message: "websocket: invalid compression negotiation", compress: false
		)
	}

	return WsCheckOutcome(
		code: 0, subprotocol: protocol, message: "", compress: offer.found
	)
}
