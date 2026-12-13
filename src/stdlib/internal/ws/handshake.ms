// ms: allow_effect ffi

import (
	Bytes, BytesBuilder from "@std/bytes.ms",
	base64_encode from "@std/data/encoding.ms",
	HttpHeaders, headers from "@std/net/http.ms",

	ms_serve_realtime_seconds from "@std/internal/abi/net.ms",
	sha1_digest from "@std/internal/crypto/crypto.ms",
	entropy_bytes from "@std/internal/crypto/random.ms",
	header_fields_valid from "@std/internal/http/client.ms",
	HeadParse, h1_format_date, h1_status_text from "@std/internal/http/h1_parse.ms",
	URL_HOST, URL_PATH, URL_PORT, URL_QUERY, find_crlf, header_canonical_name,
	header_eq_ci, header_eq_ci_range, header_token_byte, header_valid_name,
	header_valid_text, http_url_host, http_url_parse, http_url_part, parse_status_code,
	skip_blanks, trim_blanks from "@std/internal/http/headers.ms",
	ascii_alnum from "@std/internal/text/ascii.ms",
)

// Scanning of the header values a WebSocket handshake reads: token lists, the
// `permessage-deflate` offer, subprotocol lists, and origins.

AUTHORITY_PUNCT := "!$%&'()*+,-.:;=[]_~"

export fn starts_with_ci(s, prefix &Bytes) Bool {
	n := prefix.length()
	if s.length() < n { return false }

	return header_eq_ci_range(s, 0, n, prefix)
}

fn is_authority_byte(b Int) Bool {
	if ascii_alnum(b) { return true }
	return AUTHORITY_PUNCT.view_bytes().index_of_byte(b.to_uint8_wrapping()) != null
}

fn valid_authority(value &Bytes) Bool {
	var i UInt = 0
	n := value.length()

	while i < n {
		if not is_authority_byte(value.get(i).to_int()) { return false }

		i += 1
	}

	return true
}

fn is_base64_byte(b Int) Bool {
	return ascii_alnum(b) or b == 43 or b == 47
}

// Whether `text` is the Base64 text of 16 bytes.
export fn valid_challenge_key(text &Bytes) Bool {
	if text.length() != 24 { return false }
	if text.get(22) != b'=' or text.get(23) != b'=' { return false }

	var i UInt = 0

	while i < 22 {
		if not is_base64_byte(text.get(i).to_int()) { return false }

		i += 1
	}

	return true
}

fn next_token_end(s &Bytes, start UInt) UInt {
	var i UInt = start
	n := s.length()
	while i < n and header_token_byte(s.get(i).to_int()) {
		i += 1
	}
	return i
}

fn skip_token_or_quoted(s &Bytes, start UInt) UInt {
	n := s.length()
	if start >= n or s.get(start) != b'"' { return next_token_end(s, start) }

	var escape = false
	var i UInt = start + 1

	while i < n {
		b := s.get(i)

		if escape {
			escape = false
		} else if b == b'\\' {
			escape = true
		} else if b == b'"' {
			return i + 1
		}

		i += 1
	}

	return n
}

fn line_has_token(line, value &Bytes) Bool {
	n := line.length()
	var pos UInt = 0

	while true {
		tstart := skip_blanks(line, pos, line.length())
		tend := next_token_end(line, tstart)
		pos = skip_blanks(line, tend, line.length())
		if tend == tstart or (pos < n and line.get(pos) != b',') {
			return false
		}
		if header_eq_ci_range(line, tstart, tend - tstart, value) { return true }
		if pos >= n { return false }

		pos += 1
	}
}

// Whether any `name` header line lists the token `value`.
export fn token_list_contains(fields &HttpHeaders, name, value &String) Bool {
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
	end UInt
	server_flag, client_flag Bool
}

// The end of the parameter whose name ends at `kend`, past its value if it has one.
fn param_end(line &Bytes, kend UInt) UInt {
	after := skip_blanks(line, kend, line.length())
	if after >= line.length() or line.get(after) != b'=' { return after }

	vstart := skip_blanks(line, after + 1, line.length())
	return skip_blanks(line, skip_token_or_quoted(line, vstart), line.length())
}

fn param_terminated(line &Bytes, after UInt) Bool {
	if after >= line.length() { return true }

	b := line.get(after)
	return b == b',' or b == b';'
}

// Reads the `;`-separated parameters that start at `start`; null when malformed.
fn scan_params(line &Bytes, start UInt) ExtensionParams? {
	var pos UInt = start
	var srv = false
	var cli = false

	while pos < line.length() and line.get(pos) == b';' {
		kstart := skip_blanks(line, pos + 1, line.length())
		kend := next_token_end(line, kstart)
		if kend == kstart { return null }

		after := param_end(line, kend)
		if not param_terminated(line, after) { return null }

		key := line.view(kstart, kend)
		if key == "server_no_context_takeover".view_bytes() { srv = true }
		if key == "client_no_context_takeover".view_bytes() { cli = true }
		pos = after
	}

	return ExtensionParams(end: pos, server_flag: srv, client_flag: cli)
}

fn find_deflate_in_line(line &Bytes, offer &DeflateOffer) DeflateOffer {
	var out = offer
	n := line.length()
	var pos UInt = 0

	while true {
		nstart := skip_blanks(line, pos, line.length())
		nend := next_token_end(line, nstart)
		if nend == nstart { return out }

		params := scan_params(line, skip_blanks(line, nend, line.length()))
		if params == null { return out }

		pos = params.end
		if pos < n and line.get(pos) != b',' { return out }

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

export fn find_deflate(fields &HttpHeaders) DeflateOffer {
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

// Whether the comma-separated `line` lists `want` as one of its items.
fn comma_list_has(line, want &Bytes) Bool {
	n := line.length()
	var start UInt = 0
	var j UInt = 0

	while j <= n {
		if j == n or line.get(j) == b',' {
			if trim_blanks(line.view(start, j).clone()) == want { return true }

			start = j + 1
		}

		j += 1
	}

	return false
}

// The first offered subprotocol the peer's header lists, or empty.
export fn select_subprotocol(fields &HttpHeaders, offered &List[String]) String {
	lines := fields.get_all_bytes("Sec-WebSocket-Protocol")
	if lines == null or lines.is_empty() { return "" }

	line := trim_blanks(lines[0])
	if line.length() == 0 { return "" }

	for proto in offered {
		if comma_list_has(line, proto.view_bytes()) { return proto.clone() }
	}
	return ""
}

fn http_scheme(scheme &Bytes) Bool {
	return header_eq_ci(scheme, "http") or header_eq_ci(scheme, "https")
}

fn origin_matches(origin &Bytes, host &String, tls Bool, allowed &List[String]) Bool {
	sep := origin.index_of("://".to_bytes())
	if sep == null { return false }

	scheme := origin.view(0, sep)
	if not http_scheme(scheme) { return false }

	authority := origin.view(sep + 3, origin.length())
	if authority.is_empty() or not valid_authority(authority) { return false }
	if allowed.contains(origin.decode_utf8() or "") { return true }
	if not allowed.is_empty() { return false }

	expected_scheme := if tls { "https" } else { "http" }
	return header_eq_ci(scheme, expected_scheme) and header_eq_ci(authority, host)
}

// Whether the request's `Origin` is allowed: absent, listed, or the server's own.
export fn origin_allowed(
	fields &HttpHeaders, host &String, tls Bool, allowed &List[String]
) Bool {
	origins := fields.get_all_bytes("Origin")
	if origins == null or origins.is_empty() { return true }

	origin := origins[0]
	if origin.is_empty() { return true }

	return origin_matches(origin, host, tls, allowed)
}

WS_GUID := "258EAFA5-E914-47DA-95CA-C5AB0DC85B11"
WS_DEFLATE_RESPONSE := "permessage-deflate; server_no_context_takeover; client_no_context_takeover"

fn ws_accept_key(challenge &Bytes) String {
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
	buf := entropy_bytes(16).get_or(Bytes([]))
	if buf.length() != 16 { return error(key_error()) }

	return ok(base64_encode(buf, url_safe: false, padded: true))
}

type WsAcceptOutcome {
	ok Bool
	status Int
	message, subprotocol String
	compress Bool
	response Bytes
}

fn reject_outcome(status Int, message String) WsAcceptOutcome {
	return WsAcceptOutcome(
		ok: false, status: status, message: message, subprotocol: "", compress: false,
		response: Bytes([])
	)
}

// What the server knows about the upgrade request besides its headers.
export type WsRequestFacts {
	method, host String
	tls, http11 Bool
}

// The rejection a request's upgrade headers and method earn, or null.
fn upgrade_problem(facts &WsRequestFacts, fields &HttpHeaders) WsAcceptOutcome? {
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

fn switching_response(accept, chosen &String) Bytes {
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
	facts &WsRequestFacts, fields &HttpHeaders, allowed_origins,
	subprotocols &List[String]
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

export fn ws_parse_url(url &String) ParsedWsUrl? {
	raw := url.view_bytes()
	wss := starts_with_ci(raw, "wss:".view_bytes())
	if not wss and not starts_with_ci(raw, "ws:".view_bytes()) { return null }

	rest := raw.view(if wss { 3 } else { 2 }, raw.length()).decode_utf8() or ""
	parsed := http_url_parse(if wss { f"https{rest}" } else { f"http{rest}" })
	if parsed == null { return null }

	host := http_url_part(parsed, URL_HOST, false)
	port := http_url_part(parsed, URL_PORT, false)
	path := http_url_part(parsed, URL_PATH, false)
	query := http_url_part(parsed, URL_QUERY, false)
	base_path := if path.is_empty() { "/" } else { path }
	return ParsedWsUrl(
		secure: wss, dial_address: f"{host}:{http_url_part(parsed, URL_PORT, true)}",
		authority: if port.is_empty() { host } else { f"{host}:{port}" },
		tls_host: http_url_host(parsed),
		target: if query.is_empty() { base_path } else { f"{base_path}?{query}" }
	)
}

// Whether a caller-set header may be sent: not one the handshake owns.
fn settable_header(nb &Bytes) Bool {
	if not header_valid_name(nb) { return false }
	if starts_with_ci(nb, "sec-websocket-".view_bytes()) { return false }

	return not (
		header_eq_ci(nb, "upgrade") or header_eq_ci(nb, "connection")
		or header_eq_ci(nb, "host")
	)
}

export fn ws_handshake_headers_valid(fields &HttpHeaders) Bool {
	return header_fields_valid(fields, settable_header)
}

type SendField {
	name String
	value Bytes
}

fn clean_header_value(value &Bytes) Bytes {
	var out = BytesBuilder()
	var i UInt = 0
	n UInt := value.length()

	while i < n {
		b := value.get(i).to_int()
		c := if b == 13 or b == 10 { 32 } else { b }
		out.append(c.to_uint8_wrapping())
		i += 1
	}

	return trim_blanks(out.build())
}

fn join_subprotocols(subprotocols &List[String]) Bytes {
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
	key &String, subprotocols &List[String], compression Bool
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
	var pairs &List[SendField], fields &HttpHeaders, name &String, agent &Bytes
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
fn sort_fields(var pairs &List[SendField]) Void {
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
	url &ParsedWsUrl, key &String, subprotocols &List[String], fields &HttpHeaders,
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
	kind HeadParse
	status Int
	fields HttpHeaders
	used UInt
}

fn bad_head() ParsedHead {
	return ParsedHead(kind: HeadParse.Bad, status: 0, fields: headers(), used: 0)
}

fn parse_status_line(line &Bytes) Int? {
	if (
		line.length() < 12 or line.view(0, 7) != "HTTP/1.".view_bytes()
		or line.get(8) != b' '
	) {
		return null
	}
	return parse_status_code(line, 9)
}

// Adds one header line to `parsed`; false when the line is malformed.
fn parse_header_line(line &Bytes, var parsed &HttpHeaders) Bool {
	first_b := line.get(0).to_int()
	if first_b == 32 or first_b == 9 { return false }

	colon := line.index_of_byte(58)
	if colon == null { return false }

	name_bytes := line.view(0, colon)
	if not header_valid_name(name_bytes) { return false }

	val_bytes := trim_blanks(line.view(colon + 1, line.length()).clone())
	if not header_valid_text(val_bytes) { return false }

	name_str := name_bytes.decode_utf8() or ""
	return not parsed.append(name_str, val_bytes).is_error()
}

// The state of a head that has not ended yet: `Bad` once it exceeds `limit`.
fn unfinished_head(buf &Bytes, limit UInt) ParsedHead {
	return ParsedHead(
		kind: if buf.length() > limit { HeadParse.Bad } else { HeadParse.Partial },
		status: 0, fields: headers(), used: 0
	)
}

export fn ws_parse_response_head(buf &Bytes, limit UInt) ParsedHead {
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
			return ParsedHead(
				kind: HeadParse.Complete, status: status, fields: parsed, used: crlf + 2
			)
		}

		line := buf.view(pos, crlf)
		pos = crlf + 2
		if not parse_header_line(line, parsed) { return bad_head() }
	}

	return unfinished_head(buf, limit)
}

type WsCheckOutcome {
	code Int
	subprotocol, message String
	compress Bool
}

fn check_failure(code Int, message String) WsCheckOutcome {
	return WsCheckOutcome(
		code: code, subprotocol: "", message: message, compress: false
	)
}

// The first value of the header `name`, or empty.
fn first_value(fields &HttpHeaders, name &String) Bytes {
	vals := fields.get_all_bytes(name)
	if vals == null or vals.is_empty() { return Bytes([]) }

	return vals[0].clone()
}

// A deflate offer must be absent or fix both context takeovers.
fn offer_acceptable(offer &DeflateOffer) Bool {
	if not offer.found { return true }
	return offer.server_no_context_takeover and offer.client_no_context_takeover
}

export fn ws_check_response(
	status Int, fields &HttpHeaders, key &String, offered &List[String]
) WsCheckOutcome {
	accept := first_value(fields, "Sec-WebSocket-Accept")
	protocol := first_value(fields, "Sec-WebSocket-Protocol").decode_utf8() or ""
	expected := ws_accept_key(key.view_bytes()).to_bytes()
	good := (
		status == 101 and token_list_contains(fields, "Upgrade", "websocket")
		and token_list_contains(fields, "Connection", "upgrade") and accept == expected
		and (protocol.is_empty() or offered.contains(protocol))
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
