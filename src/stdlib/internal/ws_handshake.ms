// ms: allow_effect ffi

// The WebSocket opening handshake: checking an upgrade request, building the client's
// request, and parsing and checking the server's response.

import (
	Bytes, BytesBuilder from "@std/bytes.ms",
	CInt, CSize, Ptr from "@std/c.ms",
	base64_encode from "@std/data/encoding.ms",
	HttpHeaders, headers from "@std/net/http.ms",

	msrt_bytes_from_ptr from "@std/internal/c_bytes.ms",
	to_cint from "@std/internal/c_int.ms",
	sha1_digest from "@std/internal/crypto.ms",
	h1_format_date, h1_status_text from "@std/internal/http_h1_resp.ms",
	header_canonical_name,
	header_eq_ci,
	header_valid_name,
	header_valid_text from "@std/internal/http_headers.ms",
	CURLUPART_HOST,
	CURLUPART_PATH,
	CURLUPART_PORT,
	CURLUPART_QUERY,
	CURLU_DEFAULT_PORT,
	http_url_host,
	http_url_parse,
	http_url_part from "@std/internal/http_url.ms",
	DeflateOffer,
	find_deflate,
	in_string_list,
	origin_allowed,
	select_subprotocol,
	starts_with_ci,
	token_list_contains,
	trim_ows,
	valid_challenge_key from "@std/internal/ws_tokens.ms",
)

WS_GUID := "258EAFA5-E914-47DA-95CA-C5AB0DC85B11"
WS_DEFLATE_RESPONSE := "permessage-deflate; server_no_context_takeover; client_no_context_takeover"

extern fn RAND_bytes(buf Ptr[Void], num CInt) CInt

extern fn malloc(size CSize) Ptr[Void]?

extern fn free(ptr Ptr[Void]) Void

extern fn ms_serve_realtime_seconds() Int

fn ws_accept_key(challenge Bytes) String {
	var joined = BytesBuilder()
	joined.append_bytes(challenge)
	joined.append_bytes(WS_GUID.view_bytes())

	digest := sha1_digest(joined.build())
	return base64_encode(digest, url_safe: false, padded: true)
}

fn key_error() Error {
	return Error("no random bytes for the handshake key", kind: "EIO")
}

export fn ws_generate_key() String! {
	buf := malloc(16)
	if buf == null { return error(key_error()) }

	if RAND_bytes(buf, to_cint(16)) != to_cint(1) {
		free(buf)
		return error(key_error())
	}

	u8 Ptr[UInt8] := buf
	raw := msrt_bytes_from_ptr(u8.as_const(), 16)
	free(buf)
	return ok(base64_encode(raw, url_safe: false, padded: true))
}

export type WsAcceptOutcome {
	ok Bool
	status Int
	message, subprotocol String
	compress Bool
	response Bytes
}

fn reject_outcome(status Int, message String) WsAcceptOutcome {
	return WsAcceptOutcome(
		ok: false, status: status, message: message.clone(), subprotocol: "",
		compress: false, response: Bytes([])
	)
}

// What the server knows about the upgrade request besides its headers.
export type WsRequestFacts {
	method, host String
	tls, http11 Bool
}

// The rejection a request's upgrade headers and method earn, or null.
fn upgrade_problem(facts WsRequestFacts, fields HttpHeaders) WsAcceptOutcome? {
	if not facts.http11 {
		return reject_outcome(400, "websocket: upgrade needs HTTP/1.1")
	}
	if not token_list_contains(fields, "Connection", "upgrade") {
		return reject_outcome(
			400, "websocket: 'Connection' header lacks the 'upgrade' token"
		)
	}
	if not token_list_contains(fields, "Upgrade", "websocket") {
		return reject_outcome(
			400, "websocket: 'Upgrade' header lacks the 'websocket' token"
		)
	}
	if facts.method != "GET" {
		return reject_outcome(405, "websocket: upgrade method is not GET")
	}
	if token_list_contains(fields, "Sec-WebSocket-Version", "13") { return null }

	return reject_outcome(
		if fields.contains("Sec-WebSocket-Version") { 426 } else { 400 },
		"websocket: 'Sec-WebSocket-Version' header must include 13"
	)
}

fn switching_response(accept, chosen String) Bytes {
	var resp = BytesBuilder()
	resp.append_bytes(
		"HTTP/1.1 101 Switching Protocols\r\nUpgrade: websocket\r\nConnection: Upgrade\r\n".view_bytes()
	)
	resp.append_bytes(f"Sec-WebSocket-Accept: {accept}\r\n".view_bytes())
	if not chosen.is_empty() {
		resp.append_bytes(f"Sec-WebSocket-Protocol: {chosen}\r\n".view_bytes())
	}
	resp.append_bytes("\r\n".view_bytes())
	return resp.build()
}

export fn ws_accept_request(
	facts WsRequestFacts, fields HttpHeaders, allowed_origins, subprotocols List[String]
) WsAcceptOutcome {
	problem := upgrade_problem(facts, fields)
	if problem != null { return problem }
	if not origin_allowed(fields, facts.host, facts.tls, allowed_origins) {
		return reject_outcome(403, "websocket: request origin not allowed")
	}

	keys := fields.get_all_bytes("Sec-WebSocket-Key")
	if keys == null or keys.length() != 1 or not valid_challenge_key(keys[0]) {
		return reject_outcome(
			400,
			"websocket: 'Sec-WebSocket-Key' header must be the Base64 text of 16 bytes"
		)
	}

	chosen := select_subprotocol(fields, subprotocols)
	accept := ws_accept_key(keys[0])
	return WsAcceptOutcome(
		ok: true, status: 101, message: "", subprotocol: chosen.clone(),
		compress: false, response: switching_response(accept, chosen)
	)
}

export fn ws_rejected_response(status Int) Bytes {
	body_text := h1_status_text(status)
	clen := body_text.length() + 1
	var out = BytesBuilder()
	out.append_bytes(f"HTTP/1.1 {status} {body_text}\r\n".view_bytes())
	out.append_bytes("Content-Type: text/plain; charset=utf-8\r\n".view_bytes())
	out.append_bytes("Sec-Websocket-Version: 13\r\n".view_bytes())
	out.append_bytes("X-Content-Type-Options: nosniff\r\n".view_bytes())
	out.append_bytes(h1_format_date(ms_serve_realtime_seconds()))
	out.append_bytes(f"Content-Length: {clen}\r\n".view_bytes())
	out.append_bytes(f"\r\n{body_text}\n".view_bytes())
	return out.build()
}

export type ParsedWsUrl {
	secure Bool
	dial_address, authority, tls_host, target String
}

export fn ws_parse_url(url String) ParsedWsUrl? {
	raw := url.view_bytes()
	wss := starts_with_ci(raw, "wss:".view_bytes())
	if not wss and not starts_with_ci(raw, "ws:".view_bytes()) { return null }

	rest := raw.view(if wss { 3 } else { 2 }, raw.length()).decode_utf8() or ""
	parsed := http_url_parse(if wss { f"https{rest}" } else { f"http{rest}" })
	if parsed == null { return null }

	host := http_url_part(parsed, CURLUPART_HOST, 0)
	port := http_url_part(parsed, CURLUPART_PORT, 0)
	path := http_url_part(parsed, CURLUPART_PATH, 0)
	query := http_url_part(parsed, CURLUPART_QUERY, 0)
	base_path := if path.is_empty() { "/" } else { path }
	return ParsedWsUrl(
		secure: wss,
		dial_address: f"{host}:{http_url_part(parsed, CURLUPART_PORT, CURLU_DEFAULT_PORT)}",
		authority: if port.is_empty() { host.clone() } else { f"{host}:{port}" },
		tls_host: http_url_host(parsed),
		target: if query.is_empty() { base_path } else { f"{base_path}?{query}" },
	)
}

// Whether a caller-set header may be sent: not one the handshake owns.
fn settable_header(nb Bytes) Bool {
	if not header_valid_name(nb) { return false }
	if starts_with_ci(nb, "sec-websocket-".view_bytes()) { return false }

	return not (
		header_eq_ci(nb, "upgrade") or header_eq_ci(nb, "connection")
		or header_eq_ci(nb, "host")
	)
}

fn values_valid(fields HttpHeaders, name String) Bool {
	vals := fields.get_all_bytes(name)
	if vals == null { return true }

	for val in vals {
		if not header_valid_text(val) { return false }
	}
	return true
}

export fn ws_handshake_headers_valid(fields HttpHeaders) Bool {
	for name in fields.names() {
		if not settable_header(name.view_bytes()) { return false }
		if not values_valid(fields, name) { return false }
	}

	return true
}

type SendField {
	name String
	value Bytes
}

fn clean_header_value(value Bytes) Bytes {
	var out = BytesBuilder()
	var i UInt = 0
	n UInt := value.length()

	while i < n {
		b := value.get(i).to_int()
		c := if b == 13 or b == 10 { 32 } else { b }
		out.append(c.to_uint8() or 0)
		i += 1
	}

	return trim_ows(out.build())
}

fn join_subprotocols(subprotocols List[String]) Bytes {
	var out = BytesBuilder()
	var i UInt = 0

	while i < subprotocols.length() {
		if i > 0 { out.append_bytes(", ".view_bytes()) }
		out.append_bytes(subprotocols[i].view_bytes())
		i += 1
	}

	return out.build()
}

// The fields every client handshake sends.
fn handshake_fields(
	key String, subprotocols List[String], compression Bool
) List[SendField] {
	var pairs List[SendField] = [
		SendField(name: "Connection", value: "Upgrade".to_bytes()),
		SendField(name: "Sec-WebSocket-Key", value: key.to_bytes()),
		SendField(name: "Sec-WebSocket-Version", value: "13".to_bytes()),
		SendField(name: "Upgrade", value: "websocket".to_bytes())
	]
	if not subprotocols.is_empty() {
		pairs.append(SendField(
			name: "Sec-WebSocket-Protocol", value: join_subprotocols(subprotocols)
		))
	}
	if compression {
		pairs.append(SendField(
			name: "Sec-WebSocket-Extensions", value: WS_DEFLATE_RESPONSE.to_bytes()
		))
	}
	return pairs
}

// Adds the caller's values for the header `name`; returns the user agent they set, or
// `agent` when they did not.
fn add_caller_values(
	var pairs List[SendField], fields HttpHeaders, name String, agent Bytes
) Bytes {
	vals := fields.get_all_bytes(name)
	if vals == null { return agent.clone() }

	nb := name.view_bytes()
	var out = agent.clone()

	for val in vals {
		cleaned := clean_header_value(val)

		if header_eq_ci(nb, "user-agent") {
			out = cleaned
		} else {
			pairs.append(SendField(name: header_canonical_name(nb), value: cleaned))
		}
	}

	return out
}

// Sorts the fields by name, bytewise and stable.
fn sort_fields(var pairs List[SendField]) Void {
	var i UInt = 1

	while i < pairs.length() {
		moved := pairs[i].clone()
		var at UInt = i

		while at > 0 and pairs[at - 1].name > moved.name {
			pairs[at] = pairs[at - 1].clone()
			at -= 1
		}

		pairs[at] = moved
		i += 1
	}
}

export fn ws_build_client_request(
	url ParsedWsUrl, key String, subprotocols List[String], fields HttpHeaders,
	compression Bool
) Bytes {
	var pairs = handshake_fields(key, subprotocols, compression)
	var agent = "ms-http".to_bytes()
	for name in fields.names() {
		agent = add_caller_values(pairs, fields, name, agent)
	}
	sort_fields(pairs)

	var head = BytesBuilder()
	head.append_bytes(
		f"GET {url.target} HTTP/1.1\r\nHost: {url.authority}\r\nUser-Agent: ".view_bytes()
	)
	head.append_bytes(agent)
	head.append_bytes("\r\n".view_bytes())

	for field in pairs {
		head.append_bytes(field.name.view_bytes())
		head.append_bytes(": ".view_bytes())
		head.append_bytes(field.value)
		head.append_bytes("\r\n".view_bytes())
	}

	head.append_bytes("\r\n".view_bytes())
	return head.build()
}

export type ParsedHead {
	kind, status Int
	fields HttpHeaders
	used UInt
}

fn bad_head() ParsedHead {
	return ParsedHead(kind: 2, status: 0, fields: headers(), used: 0)
}

fn find_crlf(buf Bytes, start UInt) UInt? {
	n := buf.length()
	var i UInt = start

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
	var i UInt = 9

	while i < 12 {
		b := line.get(i).to_int()
		if b < 48 or b > 57 { return null }

		value = value * 10 + (b - 48)
		i += 1
	}

	if line.length() > 12 and line.get(12).to_int() != 32 { return null }

	return value
}

// Adds one header line to `parsed`; false when the line is malformed.
fn parse_header_line(line Bytes, var parsed HttpHeaders) Bool {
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

// The state of a head that has not ended yet: kind 2 once it exceeds `limit`.
fn unfinished_head(buf Bytes, limit UInt) ParsedHead {
	return ParsedHead(
		kind: if buf.length() > limit { 2 } else { 0 }, status: 0, fields: headers(),
		used: 0
	)
}

export fn ws_parse_response_head(buf Bytes, limit UInt) ParsedHead {
	first_crlf := find_crlf(buf, 0)
	if first_crlf == null { return unfinished_head(buf, limit) }

	status := parse_status_line(buf.view(0, first_crlf))
	if status == null { return bad_head() }

	var parsed = headers()
	var pos UInt = first_crlf + 2

	while true {
		crlf := find_crlf(buf, pos)
		if crlf == null { break }
		if crlf == pos {
			return ParsedHead(kind: 1, status: status, fields: parsed, used: crlf + 2)
		}

		line := buf.view(pos, crlf)
		pos = crlf + 2
		if not parse_header_line(line, parsed) { return bad_head() }
	}

	return unfinished_head(buf, limit)
}

export type WsCheckOutcome {
	code Int
	subprotocol, message String
	compress Bool
}

fn check_failure(code Int, message String) WsCheckOutcome {
	return WsCheckOutcome(
		code: code, subprotocol: "", message: message.clone(), compress: false
	)
}

// The first value of the header `name`, or empty.
fn first_value(fields HttpHeaders, name String) Bytes {
	vals := fields.get_all_bytes(name)
	if vals == null or vals.is_empty() { return Bytes([]) }

	return vals[0].clone()
}

// A deflate offer must be absent or fix both context takeovers.
fn offer_acceptable(offer DeflateOffer) Bool {
	if not offer.found { return true }
	return offer.server_no_context_takeover and offer.client_no_context_takeover
}

export fn ws_check_response(
	status Int, fields HttpHeaders, key String, offered List[String]
) WsCheckOutcome {
	accept := first_value(fields, "Sec-WebSocket-Accept")
	protocol := first_value(fields, "Sec-WebSocket-Protocol").decode_utf8() or ""
	expected := ws_accept_key(key.view_bytes()).to_bytes()
	good := (
		status == 101 and token_list_contains(fields, "Upgrade", "websocket")
		and token_list_contains(fields, "Connection", "upgrade") and accept == expected
		and (protocol.is_empty() or in_string_list(offered, protocol))
	)
	if not good { return check_failure(1, "websocket: bad handshake") }

	offer := find_deflate(fields)
	if not offer_acceptable(offer) {
		return check_failure(2, "websocket: invalid compression negotiation")
	}

	return WsCheckOutcome(
		code: 0, subprotocol: protocol, message: "", compress: offer.found
	)
}
