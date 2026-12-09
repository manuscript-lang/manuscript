// ms: allow_effect ffi

// The opening handshake of a WebSocket: the server's check of an upgrade request, its
// responses, the client's URL and request.

import (
	Bytes, BytesBuilder from "@std/bytes.ms",
	CInt, CSize, Ptr from "@std/c.ms",
	base64_encode from "@std/data/encoding.ms",
	HttpHeaders from "@std/net/http.ms",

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
	in_string_list,
	starts_with_ci,
	token_list_contains,
	trim_ows from "@std/internal/ws_tokens.ms",
)

WS_GUID := "258EAFA5-E914-47DA-95CA-C5AB0DC85B11"
WS_DEFLATE_RESPONSE := "permessage-deflate; server_no_context_takeover; client_no_context_takeover"

extern fn RAND_bytes(buf Ptr[Void], num CInt) CInt

extern fn malloc(size CSize) Ptr[Void]?

extern fn free(ptr Ptr[Void]) Void

extern fn ms_serve_realtime_seconds() Int

fn in_range(b, low, high Int) Bool {
	return b >= low and b <= high
}

fn is_alnum_byte(b Int) Bool {
	return in_range(b, 48, 57) or in_range(b, 65, 90) or in_range(b, 97, 122)
}

// Punctuation allowed in an origin's authority besides the range 36-46: ! : ; = [ ] _ ~
AUTHORITY_PUNCTUATION List[Int] := [33, 58, 59, 61, 91, 93, 95, 126]

fn is_authority_byte(b Int) Bool {
	if is_alnum_byte(b) or in_range(b, 36, 46) { return true }

	for punct in AUTHORITY_PUNCTUATION {
		if b == punct { return true }
	}
	return false
}

fn valid_authority(value Bytes) Bool {
	var i = 0
	n := value.length()

	while i < n {
		if not is_authority_byte(value.get(i).to_int()) { return false }

		i += 1
	}

	return true
}

export fn ws_accept_key(challenge Bytes) String {
	var joined = BytesBuilder()
	joined.append_bytes(challenge)
	joined.append_bytes(WS_GUID.view_bytes())

	digest := sha1_digest(joined.build())
	return base64_encode(digest, url_safe: false, padded: true)
}

export fn ws_generate_key() String! {
	buf := malloc(16)
	if buf == null {
		return error(Error("no random bytes for the handshake key", kind: "EIO"))
	}

	if RAND_bytes(buf, to_cint(16)) != to_cint(1) {
		free(buf)
		return error(Error("no random bytes for the handshake key", kind: "EIO"))
	}

	u8 Ptr[UInt8] := buf
	raw := msrt_bytes_from_ptr(u8.as_const(), 16)
	free(buf)
	return ok(base64_encode(raw, url_safe: false, padded: true))
}

// A `Sec-WebSocket-Key`: the Base64 text of 16 bytes, which is 22 characters and `==`.
fn valid_challenge_key(text Bytes) Bool {
	if text.length() != 24 { return false }
	if text.get(22).to_int() != 61 or text.get(23).to_int() != 61 { return false }

	var i = 0

	while i < 22 {
		b := text.get(i).to_int()
		if not (is_alnum_byte(b) or b == 43 or b == 47) { return false }

		i += 1
	}

	return true
}

// Whether `proto` is one of the comma-separated names of `line`.
fn line_names_protocol(line, proto Bytes) Bool {
	n := line.length()
	var start = 0
	var j = 0

	while j <= n {
		if j == n or line.get(j).to_int() == 44 {
			if trim_ows(line.view(start, j).clone()) == proto { return true }

			start = j + 1
		}

		j += 1
	}

	return false
}

fn select_subprotocol(fields HttpHeaders, offered List[String]) String {
	lines := fields.get_all_bytes("Sec-WebSocket-Protocol")
	if lines == null or lines.is_empty() { return "" }

	line := trim_ows(lines[0])
	if line.length() == 0 { return "" }

	for proto in offered {
		if line_names_protocol(line, proto.view_bytes()) { return proto.clone() }
	}
	return ""
}

// Where the authority of `origin` starts (after `://`); null when the origin is not an
// `http` or `https` URL with a valid authority.
fn origin_authority_start(origin Bytes) Int? {
	sep := origin.index_of("://".to_bytes())
	if sep == null { return null }

	scheme := origin.view(0, sep)
	if not header_eq_ci(scheme, "http") and not header_eq_ci(scheme, "https") {
		return null
	}

	authority := origin.view(sep + 3, origin.length())
	if authority.is_empty() or not valid_authority(authority) { return null }

	return sep + 3
}

fn origin_allowed(
	fields HttpHeaders, host String, tls Bool, allowed List[String]
) Bool {
	origins := fields.get_all_bytes("Origin")
	if origins == null or origins.is_empty() { return true }

	origin := origins[0]
	if origin.is_empty() { return true }

	start := origin_authority_start(origin)
	if start == null { return false }

	origin_str := origin.decode_utf8() or ""
	if in_string_list(allowed, origin_str) { return true }
	if not allowed.is_empty() { return false }

	expected_scheme := if tls { "https" } else { "http" }
	scheme := origin.view(0, start - 3)
	authority := origin.view(start, origin.length())
	return header_eq_ci(scheme, expected_scheme) and header_eq_ci(authority, host)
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

// The request line and connection facts a server checks an upgrade against.
export type WsUpgradeRequest {
	method, host String
	tls, http11 Bool
}

// What a server accepts: the origins and subprotocols, and the largest message.
export type WsUpgradePolicy {
	allowed_origins, subprotocols List[String]
	max_message_bytes Int?
}

// A rejection when `Connection` or `Upgrade` does not ask for a WebSocket.
fn upgrade_header_rejection(fields HttpHeaders) WsAcceptOutcome? {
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

	return null
}

fn version_rejection(fields HttpHeaders) WsAcceptOutcome? {
	if token_list_contains(fields, "Sec-WebSocket-Version", "13") { return null }

	has := fields.contains("Sec-WebSocket-Version")
	return reject_outcome(
		if has { 426 } else { 400 },
		"websocket: 'Sec-WebSocket-Version' header must include 13"
	)
}

fn accept_response(accept, chosen String) Bytes {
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

// The first rejection among the checks that precede the key, or null.
fn request_rejection(
	req WsUpgradeRequest, fields HttpHeaders, policy WsUpgradePolicy
) WsAcceptOutcome? {
	if not req.http11 {
		return reject_outcome(400, "websocket: upgrade needs HTTP/1.1")
	}

	headers_bad := upgrade_header_rejection(fields)
	if headers_bad != null { return headers_bad }
	if req.method != "GET" {
		return reject_outcome(405, "websocket: upgrade method is not GET")
	}

	version_bad := version_rejection(fields)
	if version_bad != null { return version_bad }
	if not origin_allowed(fields, req.host, req.tls, policy.allowed_origins) {
		return reject_outcome(403, "websocket: request origin not allowed")
	}

	return null
}

export fn ws_accept_request(
	req WsUpgradeRequest, fields HttpHeaders, policy WsUpgradePolicy
) WsAcceptOutcome {
	rejection := request_rejection(req, fields, policy)
	if rejection != null { return rejection }

	keys := fields.get_all_bytes("Sec-WebSocket-Key")
	if keys == null or keys.length() != 1 or not valid_challenge_key(keys[0]) {
		return reject_outcome(
			400,
			"websocket: 'Sec-WebSocket-Key' header must be the Base64 text of 16 bytes"
		)
	}

	chosen := select_subprotocol(fields, policy.subprotocols)
	response := accept_response(ws_accept_key(keys[0]), chosen)
	return WsAcceptOutcome(
		ok: true, status: 101, message: "", subprotocol: chosen, compress: false,
		response: response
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

fn header_values_valid(fields HttpHeaders, name String) Bool {
	vals := fields.get_all_bytes(name)
	if vals == null { return true }

	for val in vals {
		if not header_valid_text(val) { return false }
	}
	return true
}

fn header_name_reserved(nb Bytes) Bool {
	return (
		not header_valid_name(nb) or header_eq_ci(nb, "upgrade")
		or header_eq_ci(nb, "connection") or header_eq_ci(nb, "host")
		or starts_with_ci(nb, "sec-websocket-".view_bytes())
	)
}

export fn ws_handshake_headers_valid(fields HttpHeaders) Bool {
	for name in fields.names() {
		if header_name_reserved(name.view_bytes()) { return false }
		if not header_values_valid(fields, name) { return false }
	}

	return true
}

type SendField {
	name String
	value Bytes
}

fn clean_header_value(value Bytes) Bytes {
	var out = BytesBuilder()
	var i = 0
	n := value.length()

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
	var i = 0

	while i < subprotocols.length() {
		if i > 0 { out.append_bytes(", ".view_bytes()) }
		out.append_bytes(subprotocols[i].view_bytes())
		i += 1
	}

	return out.build()
}

// What a client asks for: the request target, the `Host` value, the key, the
// subprotocols to offer, and whether to offer compression.
export type WsClientRequest {
	target, host, key String
	subprotocols List[String]
	compression Bool
}

fn handshake_fields(req WsClientRequest) List[SendField] {
	var pairs List[SendField] = [
		SendField(name: "Connection", value: "Upgrade".to_bytes()),
		SendField(name: "Sec-WebSocket-Key", value: req.key.to_bytes()),
		SendField(name: "Sec-WebSocket-Version", value: "13".to_bytes()),
		SendField(name: "Upgrade", value: "websocket".to_bytes())
	]
	if not req.subprotocols.is_empty() {
		pairs.append(SendField(
			name: "Sec-WebSocket-Protocol", value: join_subprotocols(req.subprotocols)
		))
	}
	if req.compression {
		pairs.append(SendField(
			name: "Sec-WebSocket-Extensions", value: WS_DEFLATE_RESPONSE.to_bytes()
		))
	}
	return pairs
}

// Adds the caller's headers to `pairs` and returns the `User-Agent` they chose.
fn add_custom_fields(var pairs List[SendField], fields HttpHeaders) Bytes {
	var agent = "ms-http".to_bytes()

	for name in fields.names() {
		nb := name.view_bytes()
		vals := fields.get_all_bytes(name)
		if vals == null { continue }

		for val in vals {
			cleaned := clean_header_value(val)

			if header_eq_ci(nb, "user-agent") {
				agent = cleaned
			} else {
				pairs.append(SendField(name: header_canonical_name(nb), value: cleaned))
			}
		}
	}

	return agent
}

// Sorts `pairs` by name bytewise; an insertion sort, so equal names keep their order.
fn sort_fields(var pairs List[SendField]) Void {
	var i = 1

	while i < pairs.length() {
		moved := pairs[i].clone()
		var at = i

		while at > 0 and pairs[at - 1].name > moved.name {
			pairs[at] = pairs[at - 1].clone()
			at -= 1
		}

		pairs[at] = moved
		i += 1
	}
}

export fn ws_build_client_request(req WsClientRequest, fields HttpHeaders) Bytes {
	var pairs = handshake_fields(req)
	agent := add_custom_fields(pairs, fields)
	sort_fields(pairs)

	var head = BytesBuilder()
	head.append_bytes(
		f"GET {req.target} HTTP/1.1\r\nHost: {req.host}\r\nUser-Agent: ".view_bytes()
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
