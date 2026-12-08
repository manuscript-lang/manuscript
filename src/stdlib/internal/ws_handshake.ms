// ms: allow_effect ffi

import (
	Bytes, BytesBuilder from "@std/bytes.ms",
	CInt, CSize, CUInt, ConstPtr, Ptr, bytes_ptr, pointer_to from "@std/c.ms",
	base64_encode from "@std/data/encoding.ms",
	is_valid from "@std/data/utf8.ms",
	HttpHeaders from "@std/net/http.ms",

	msrt_bytes_from_ptr from "@std/internal/c_bytes.ms",
	sha1_digest from "@std/internal/crypto.ms",
	msstd_http_headers_append,
	msstd_http_headers_names,
	msstd_http_headers_new,
	msstd_http_headers_values from "@std/internal/http.ms",
)

WS_GUID := "258EAFA5-E914-47DA-95CA-C5AB0DC85B11"
WS_DEFLATE_RESPONSE := "permessage-deflate; server_no_context_takeover; client_no_context_takeover"
CURLUE_OK := 0
CURLUPART_URL := 0
CURLUPART_SCHEME := 1
CURLUPART_HOST := 5
CURLUPART_PORT := 6
CURLUPART_PATH := 7
CURLUPART_QUERY := 8
CURLU_DEFAULT_PORT := 1
CURLU_PATH_AS_IS := 16

extern fn RAND_bytes(buf Ptr[Void], num CInt) CInt

extern fn calloc(count, size CSize) Ptr[Void]?

extern fn malloc(size CSize) Ptr[Void]?

extern fn free(ptr Ptr[Void]) Void

extern fn memcpy(dst Ptr[Void], src ConstPtr[Void], n CSize) Ptr[Void]?

extern fn strlen(s ConstPtr[UInt8]) CSize

extern fn curl_url() Ptr[Void]?

extern fn curl_url_set(
	url Ptr[Void],
	part CInt,
	content ConstPtr[UInt8],
	flags CUInt,
) CInt

extern fn curl_url_get(
	url Ptr[Void],
	part CInt,
	content Ptr[Ptr[UInt8]?],
	flags CUInt,
) CInt

extern fn curl_url_cleanup(url Ptr[Void]?) Void

extern fn curl_free(ptr Ptr[Void]?) Void

extern fn ms_serve_realtime_seconds() Int

fn to_cint(value Int) CInt {
	return value.to_int32() or 0
}

fn to_cuint(value Int) CUInt {
	return value.to_uint32() or 0
}

fn to_csize(value Int) CSize {
	positive := if value > 0 { value } else { 0 }
	return positive.to_uint64() or 0
}

fn ascii_lower(b Int) Int {
	if b >= 65 and b <= 90 { return b + 32 }
	return b
}

fn ascii_upper(b Int) Int {
	if b >= 97 and b <= 122 { return b - 32 }
	return b
}

fn ascii_equal_ci(a, b Bytes) Bool {
	if a.length() != b.length() { return false }

	var i = 0
	n := a.length()

	while i < n {
		if ascii_lower(a.get(i).to_int()) != ascii_lower(b.get(i).to_int()) {
			return false
		}

		i += 1
	}

	return true
}

fn starts_with_ci(s, prefix Bytes) Bool {
	n := prefix.length()
	if s.length() < n { return false }

	return ascii_equal_ci(s.view(0, n), prefix)
}

fn is_token_octet(b Int) Bool {
	if (b >= 48 and b <= 57) or (b >= 65 and b <= 90) or (b >= 97 and b <= 122) {
		return true
	}
	return (
		b == 33
		or b == 35
		or b == 36
		or b == 37
		or b == 38
		or b == 39
		or b == 42
		or b == 43
		or b == 45
		or b == 46
		or b == 94
		or b == 95
		or b == 96
		or b == 124
		or b == 126
	)
}

export fn ws_valid_token(text Bytes) Bool {
	n := text.length()
	if n == 0 { return false }

	var i = 0

	while i < n {
		if not is_token_octet(text.get(i).to_int()) { return false }

		i += 1
	}

	return true
}

export fn ws_valid_header_value(value Bytes) Bool {
	var i = 0
	n := value.length()

	while i < n {
		b := value.get(i).to_int()
		if (b < 32 and b != 9) or b == 127 { return false }

		i += 1
	}

	return is_valid(value)
}

fn canonical_header_name(name Bytes) String {
	n := name.length()
	var out = BytesBuilder()
	var upper = true
	var i = 0

	while i < n {
		b := name.get(i).to_int()
		if not is_token_octet(b) { return name.decode_utf8() or "" }

		c := if upper { ascii_upper(b) } else { ascii_lower(b) }
		out.append(c.to_uint8() or 0)
		upper = b == 45
		i += 1
	}

	return out.build().decode_utf8() or ""
}

fn is_authority_byte(b Int) Bool {
	if (b >= 48 and b <= 57) or (b >= 65 and b <= 90) or (b >= 97 and b <= 122) {
		return true
	}
	return (
		b == 33
		or (b >= 36 and b <= 46)
		or b == 58
		or b == 59
		or b == 61
		or b == 91
		or b == 93
		or b == 95
		or b == 126
	)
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

fn ws_accept_key(challenge Bytes) String {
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

fn valid_challenge_key(text Bytes) Bool {
	if text.length() != 24 or text.get(
		22
	).to_int() != 61 or text.get(23).to_int() != 61 {
		return false
	}

	var i = 0

	while i < 22 {
		b := text.get(i).to_int()
		digit := (
			(b >= 65 and b <= 90)
			or (b >= 97 and b <= 122)
			or (b >= 48 and b <= 57)
			or b == 43
			or b == 47
		)
		if not digit { return false }

		i += 1
	}

	return true
}

fn skip_space_at(s Bytes, start Int) Int {
	var i = start
	n := s.length()
	while i < n and (s.get(i).to_int() == 32 or s.get(i).to_int() == 9) {
		i += 1
	}
	return i
}

fn next_token_end(s Bytes, start Int) Int {
	var i = start
	n := s.length()
	while i < n and is_token_octet(s.get(i).to_int()) {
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
		if ascii_equal_ci(line.view(tstart, tend), value) { return true }
		if pos >= n { return false }

		pos += 1
	}
}

fn token_list_contains(fields HttpHeaders, name, value String) Bool {
	lines := msstd_http_headers_values(fields, name)
	if lines == null { return false }

	needle := value.view_bytes()
	for line in lines {
		if line_has_token(line, needle) { return true }
	}
	return false
}

type DeflateOffer {
	found, server_no_context_takeover, client_no_context_takeover Bool
}

fn find_deflate_in_line(line Bytes, offer DeflateOffer) DeflateOffer {
	var out = offer
	n := line.length()
	var pos = 0

	while true {
		nstart := skip_space_at(line, pos)
		nend := next_token_end(line, nstart)
		if nend == nstart { return out }

		pos = skip_space_at(line, nend)

		var srv = false
		var cli = false

		while pos < n and line.get(pos).to_int() == 59 {
			kstart := skip_space_at(line, pos + 1)
			kend := next_token_end(line, kstart)
			if kend == kstart { return out }

			var after = skip_space_at(line, kend)

			if after < n and line.get(after).to_int() == 61 {
				vstart := skip_space_at(line, after + 1)
				vend := skip_token_or_quoted(line, vstart)
				after = skip_space_at(line, vend)
			}

			if (
				after < n
				and line.get(after).to_int() != 44
				and line.get(after).to_int() != 59
			) {
				return out
			}

			key := line.view(kstart, kend)
			if key == "server_no_context_takeover".view_bytes() { srv = true }
			if key == "client_no_context_takeover".view_bytes() { cli = true }
			pos = after
		}

		if pos < n and line.get(pos).to_int() != 44 { return out }

		if (
			not out.found
			and line.view(nstart, nend) == "permessage-deflate".view_bytes()
		) {
			out = DeflateOffer(
				found: true,
				server_no_context_takeover: srv,
				client_no_context_takeover: cli,
			)
		}
		if pos >= n { return out }

		pos += 1
	}
}

fn find_deflate(fields HttpHeaders) DeflateOffer {
	var offer = DeflateOffer(
		found: false,
		server_no_context_takeover: false,
		client_no_context_takeover: false,
	)
	lines := msstd_http_headers_values(fields, "Sec-WebSocket-Extensions")
	if lines == null { return offer }

	for line in lines {
		offer = find_deflate_in_line(line, offer)
	}
	return offer
}

fn trim_ows(s Bytes) Bytes {
	n := s.length()
	start := skip_space_at(s, 0)
	var stop = n
	while (
		stop > start
		and (s.get(stop - 1).to_int() == 32 or s.get(stop - 1).to_int() == 9)
	) {
		stop -= 1
	}
	if stop <= start { return Bytes([]) }

	return s.view(start, stop).clone()
}

fn select_subprotocol(fields HttpHeaders, offered List[String]) String {
	lines := msstd_http_headers_values(fields, "Sec-WebSocket-Protocol")
	if lines == null or lines.is_empty() { return "" }

	line := trim_ows(lines[0])
	n := line.length()
	if n == 0 { return "" }

	for proto in offered {
		pbytes := proto.view_bytes()
		var start = 0
		var j = 0

		while j <= n {
			if j == n or line.get(j).to_int() == 44 {
				part := trim_ows(line.view(start, j).clone())
				if part == pbytes { return proto.clone() }

				start = j + 1
			}

			j += 1
		}
	}

	return ""
}

fn in_string_list(list List[String], value String) Bool {
	for item in list {
		if item == value { return true }
	}
	return false
}

fn origin_allowed(
	fields HttpHeaders,
	host String,
	tls Bool,
	allowed List[String],
) Bool {
	origins := msstd_http_headers_values(fields, "Origin")
	if origins == null or origins.is_empty() { return true }

	origin := origins[0]
	if origin.is_empty() { return true }

	sep := origin.index_of("://".to_bytes())
	if sep == null { return false }

	scheme := origin.view(0, sep)
	if (
		not ascii_equal_ci(scheme, "http".view_bytes())
		and not ascii_equal_ci(scheme, "https".view_bytes())
	) {
		return false
	}

	authority := origin.view(sep + 3, origin.length())
	if authority.is_empty() or not valid_authority(authority) { return false }

	origin_str := origin.decode_utf8() or ""
	if in_string_list(allowed, origin_str) { return true }
	if not allowed.is_empty() { return false }

	expected_scheme := if tls { "https" } else { "http" }
	return (
		ascii_equal_ci(scheme, expected_scheme.view_bytes())
		and ascii_equal_ci(authority, host.view_bytes())
	)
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
		ok: false,
		status: status,
		message: message.clone(),
		subprotocol: "",
		compress: false,
		response: Bytes([]),
	)
}

export fn ws_accept_request(
	method,
	host String,
	tls,
	http11 Bool,
	fields HttpHeaders,
	allowed_origins,
	subprotocols List[String],
) WsAcceptOutcome {
	if not http11 {
		return reject_outcome(400, "websocket: upgrade needs HTTP/1.1")
	}
	if not token_list_contains(fields, "Connection", "upgrade") {
		return reject_outcome(
			400,
			"websocket: 'Connection' header lacks the 'upgrade' token",
		)
	}
	if not token_list_contains(fields, "Upgrade", "websocket") {
		return reject_outcome(
			400,
			"websocket: 'Upgrade' header lacks the 'websocket' token",
		)
	}
	if method != "GET" {
		return reject_outcome(405, "websocket: upgrade method is not GET")
	}

	if not token_list_contains(fields, "Sec-WebSocket-Version", "13") {
		has := msstd_http_headers_values(fields, "Sec-WebSocket-Version") != null
		return reject_outcome(
			if has { 426 } else { 400 },
			"websocket: 'Sec-WebSocket-Version' header must include 13",
		)
	}

	if not origin_allowed(fields, host, tls, allowed_origins) {
		return reject_outcome(403, "websocket: request origin not allowed")
	}

	keys := msstd_http_headers_values(fields, "Sec-WebSocket-Key")
	if keys == null or keys.length() != 1 or not valid_challenge_key(keys[0]) {
		return reject_outcome(
			400,
			"websocket: 'Sec-WebSocket-Key' header must be the Base64 text of 16 bytes",
		)
	}

	chosen := select_subprotocol(fields, subprotocols)
	accept := ws_accept_key(keys[0])
	var resp = BytesBuilder()
	resp.append_bytes(
		"HTTP/1.1 101 Switching Protocols\r\nUpgrade: websocket\r\nConnection: Upgrade\r\n".view_bytes()
	)
	resp.append_bytes(f"Sec-WebSocket-Accept: {accept}\r\n".view_bytes())
	if not chosen.is_empty() {
		resp.append_bytes(f"Sec-WebSocket-Protocol: {chosen}\r\n".view_bytes())
	}
	resp.append_bytes("\r\n".view_bytes())
	return WsAcceptOutcome(
		ok: true,
		status: 101,
		message: "",
		subprotocol: chosen,
		compress: false,
		response: resp.build(),
	)
}

fn status_text_for(status Int) String {
	if status == 400 { return "Bad Request" }
	if status == 403 { return "Forbidden" }
	if status == 405 { return "Method Not Allowed" }
	if status == 426 { return "Upgrade Required" }

	return f"status code {status}"
}

fn floor_div(a, b Int) Int {
	q := a / b
	if a % b != 0 and (a < 0) != (b < 0) { return q - 1 }

	return q
}

fn floor_mod(a, b Int) Int {
	return a - floor_div(a, b) * b
}

fn pad2(n Int) String {
	d0 := n / 10 % 10
	d1 := n % 10
	return f"{d0}{d1}"
}

fn http_date_gmt(unix_seconds Int) String {
	days_names := ["Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat"]
	months_names := [
		"Jan", "Feb", "Mar", "Apr", "May", "Jun", "Jul", "Aug", "Sep", "Oct", "Nov",
		"Dec"
	]
	days := floor_div(unix_seconds, 86400)
	rest := floor_mod(unix_seconds, 86400)
	z := days + 719468
	era := floor_div(z, 146097)
	doe := z - era * 146097
	yoe := (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365
	doy := doe - (365 * yoe + yoe / 4 - yoe / 100)
	mp := (5 * doy + 2) / 153
	day := doy - (153 * mp + 2) / 5 + 1
	month := if mp < 10 { mp + 3 } else { mp - 9 }
	year := yoe + era * 400 + (if month <= 2 { 1 } else { 0 })
	wday := days_names[floor_mod(days + 4, 7)]
	mon := months_names[month - 1]
	hh := pad2(rest / 3600)
	mm := pad2(rest % 3600 / 60)
	ss := pad2(rest % 60)
	dd := pad2(day)
	return f"{wday}, {dd} {mon} {year} {hh}:{mm}:{ss} GMT"
}

export fn ws_rejected_response(status Int) Bytes {
	body_text := status_text_for(status)
	date_str := http_date_gmt(ms_serve_realtime_seconds())
	clen := body_text.length() + 1
	var out = BytesBuilder()
	out.append_bytes(f"HTTP/1.1 {status} {body_text}\r\n".view_bytes())
	out.append_bytes("Content-Type: text/plain; charset=utf-8\r\n".view_bytes())
	out.append_bytes("Sec-Websocket-Version: 13\r\n".view_bytes())
	out.append_bytes("X-Content-Type-Options: nosniff\r\n".view_bytes())
	out.append_bytes(f"Date: {date_str}\r\n".view_bytes())
	out.append_bytes(f"Content-Length: {clen}\r\n".view_bytes())
	out.append_bytes(f"\r\n{body_text}\n".view_bytes())
	return out.build()
}

export type ParsedWsUrl {
	secure Bool
	dial_address, authority, tls_host, target String
}

fn cstr_alloc(text Bytes) Ptr[UInt8]? {
	n := text.length()
	raw := calloc(to_csize(1), to_csize(n + 1))
	if raw == null { return null }

	if n > 0 { void memcpy(raw, bytes_ptr(text), to_csize(n)) }

	u8 Ptr[UInt8] := raw
	return u8
}

fn curl_part(url Ptr[Void], which, flags Int) String {
	var ptr Ptr[UInt8]? = null
	if (
		curl_url_get(
			url,
			to_cint(which),
			pointer_to(ptr),
			to_cuint(flags),
		) != to_cint(CURLUE_OK)
	) {
		return ""
	}

	p := ptr
	if p == null { return "" }

	len := strlen(p.as_const()).to_int() or 0
	raw := msrt_bytes_from_ptr(p.as_const(), len)
	curl_free(p)
	return raw.decode_utf8() or ""
}

fn ascii_lower_str(text String) String {
	b := text.view_bytes()
	var out = BytesBuilder()
	var i = 0
	n := b.length()

	while i < n {
		out.append(ascii_lower(b.get(i).to_int()).to_uint8() or 0)
		i += 1
	}

	return out.build().decode_utf8() or ""
}

export fn ws_parse_url(url String) ParsedWsUrl? {
	raw := url.view_bytes()
	if raw.is_empty() or raw.index_of_byte(
		0
	) != null { return null }

	wss := starts_with_ci(raw, "wss:".view_bytes())
	ws := starts_with_ci(raw, "ws:".view_bytes())
	if not ws and not wss { return null }

	skip := if wss { 3 } else { 2 }
	var http_url = BytesBuilder()
	http_url.append_bytes((if wss { "https" } else { "http" }).view_bytes())
	http_url.append_bytes(raw.view(skip, raw.length()))

	cstr := cstr_alloc(http_url.build())
	if cstr == null { return null }

	handle := curl_url()

	if handle == null {
		free(cstr)
		return null
	}

	rc := curl_url_set(
		handle,
		to_cint(CURLUPART_URL),
		cstr.as_const(),
		to_cuint(CURLU_PATH_AS_IS),
	)
	free(cstr)

	if rc != to_cint(CURLUE_OK) {
		curl_url_cleanup(handle)
		return null
	}

	scheme := curl_part(handle, CURLUPART_SCHEME, 0)

	if scheme != "http" and scheme != "https" {
		curl_url_cleanup(handle)
		return null
	}

	host := curl_part(handle, CURLUPART_HOST, 0)
	port := curl_part(handle, CURLUPART_PORT, 0)
	def_port := curl_part(handle, CURLUPART_PORT, CURLU_DEFAULT_PORT)
	path := curl_part(handle, CURLUPART_PATH, 0)
	query := curl_part(handle, CURLUPART_QUERY, 0)
	curl_url_cleanup(handle)

	var tls_host = host.clone()
	hb := tls_host.view_bytes()
	if (
		hb.length() >= 2
		and hb.get(0).to_int() == 91
		and hb.get(hb.length() - 1).to_int() == 93
	) {
		tls_host = tls_host.slice(1, tls_host.length() - 1)
	}
	tls_host = ascii_lower_str(tls_host)

	dial_address := f"{host}:{def_port}"
	authority := if port.is_empty() { host.clone() } else { f"{host}:{port}" }
	base_path := if path.is_empty() { "/" } else { path }
	target := if query.is_empty() { base_path } else { f"{base_path}?{query}" }
	return ParsedWsUrl(
		secure: wss,
		dial_address: dial_address,
		authority: authority,
		tls_host: tls_host,
		target: target,
	)
}

export fn ws_handshake_headers_valid(fields HttpHeaders) Bool {
	for name in msstd_http_headers_names(fields) {
		nb := name.view_bytes()
		if (
			not ws_valid_token(nb)
			or ascii_equal_ci(nb, "upgrade".view_bytes())
			or ascii_equal_ci(nb, "connection".view_bytes())
			or ascii_equal_ci(nb, "host".view_bytes())
			or starts_with_ci(nb, "sec-websocket-".view_bytes())
		) {
			return false
		}

		vals := msstd_http_headers_values(fields, name)
		if vals != null {
			for val in vals {
				if not ws_valid_header_value(val) { return false }
			}
		}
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

export fn ws_build_client_request(
	target,
	host,
	key String,
	subprotocols List[String],
	fields HttpHeaders,
	compression Bool,
) Bytes {
	var pairs List[SendField] = [
		SendField(name: "Connection", value: "Upgrade".to_bytes()),
		SendField(name: "Sec-WebSocket-Key", value: key.to_bytes()),
		SendField(name: "Sec-WebSocket-Version", value: "13".to_bytes()),
		SendField(name: "Upgrade", value: "websocket".to_bytes()),
	]
	if not subprotocols.is_empty() {
		pairs.append(
			SendField(
				name: "Sec-WebSocket-Protocol",
				value: join_subprotocols(subprotocols),
			)
		)
	}
	if compression {
		pairs.append(
			SendField(
				name: "Sec-WebSocket-Extensions",
				value: WS_DEFLATE_RESPONSE.to_bytes(),
			)
		)
	}

	var agent = "ms-http".to_bytes()

	for name in msstd_http_headers_names(fields) {
		nb := name.view_bytes()
		vals := msstd_http_headers_values(fields, name)

		if vals != null {
			for val in vals {
				cleaned := clean_header_value(val)

				if ascii_equal_ci(nb, "user-agent".view_bytes()) {
					agent = cleaned
				} else {
					pairs.append(
						SendField(
							name: canonical_header_name(nb),
							value: cleaned,
						)
					)
				}
			}
		}
	}

	// Insertion sort pairs by name bytewise (stable).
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

	var head = BytesBuilder()
	head.append_bytes(
		f"GET {target} HTTP/1.1\r\nHost: {host}\r\nUser-Agent: ".view_bytes()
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
	used Int
}

fn find_crlf(buf Bytes, start Int) Int? {
	n := buf.length()
	var i = start

	while i + 1 < n {
		if buf.get(i).to_int() == 13 and buf.get(
			i + 1
		).to_int() == 10 { return i }

		i += 1
	}

	return null
}

fn parse_status_line(line Bytes) Int? {
	if (
		line.length() < 12
		or line.view(0, 7) != "HTTP/1.".view_bytes()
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

export fn ws_parse_response_head(buf Bytes, limit Int) ParsedHead {
	empty := msstd_http_headers_new()
	first_crlf := find_crlf(buf, 0)
	if first_crlf == null {
		return ParsedHead(
			kind: if buf.length() > limit { 2 } else { 0 },
			status: 0,
			fields: empty,
			used: 0,
		)
	}

	status := parse_status_line(buf.view(0, first_crlf))
	if status == null { return ParsedHead(kind: 2, status: 0, fields: empty, used: 0) }

	parsed := msstd_http_headers_new()
	var pos = first_crlf + 2

	while true {
		crlf := find_crlf(buf, pos)
		if crlf == null { break }
		if crlf == pos {
			return ParsedHead(kind: 1, status: status, fields: parsed, used: crlf + 2)
		}

		line := buf.view(pos, crlf)
		pos = crlf + 2

		first_b := line.get(0).to_int()
		if first_b == 32 or first_b == 9 {
			return ParsedHead(kind: 2, status: 0, fields: empty, used: 0)
		}

		colon := line.index_of_byte(58)
		if colon == null {
			return ParsedHead(kind: 2, status: 0, fields: empty, used: 0)
		}

		name_bytes := line.view(0, colon)
		if not ws_valid_token(name_bytes) {
			return ParsedHead(kind: 2, status: 0, fields: empty, used: 0)
		}

		val_bytes := trim_ows(line.view(colon + 1, line.length()).clone())
		if not ws_valid_header_value(val_bytes) {
			return ParsedHead(kind: 2, status: 0, fields: empty, used: 0)
		}

		name_str := name_bytes.decode_utf8() or ""
		if msstd_http_headers_append(parsed, name_str, val_bytes).is_error() {
			return ParsedHead(kind: 2, status: 0, fields: empty, used: 0)
		}
	}

	return ParsedHead(
		kind: if buf.length() > limit { 2 } else { 0 },
		status: 0,
		fields: empty,
		used: 0,
	)
}

export type WsCheckOutcome {
	code Int
	subprotocol, message String
	compress Bool
}

export fn ws_check_response(
	status Int,
	fields HttpHeaders,
	key String,
	offered List[String],
) WsCheckOutcome {
	accept_vals := msstd_http_headers_values(fields, "Sec-WebSocket-Accept")
	var accept = Bytes([])
	if accept_vals != null {
		if not accept_vals.is_empty() {
			accept = accept_vals[0].clone()
		}
	}

	proto_vals := msstd_http_headers_values(fields, "Sec-WebSocket-Protocol")
	var protocol = ""
	if proto_vals != null {
		if not proto_vals.is_empty() {
			protocol = proto_vals[0].decode_utf8() or ""
		}
	}

	expected := ws_accept_key(key.view_bytes()).to_bytes()
	good := (
		status == 101
		and token_list_contains(fields, "Upgrade", "websocket")
		and token_list_contains(fields, "Connection", "upgrade")
		and accept == expected
		and (protocol.is_empty() or in_string_list(offered, protocol))
	)
	if not good {
		return WsCheckOutcome(
			code: 1,
			subprotocol: "",
			message: "websocket: bad handshake",
			compress: false,
		)
	}

	offer := find_deflate(fields)
	if (
		offer.found
		and not (
			offer.server_no_context_takeover
			and offer.client_no_context_takeover
		)
	) {
		return WsCheckOutcome(
			code: 2,
			subprotocol: "",
			message: "websocket: invalid compression negotiation",
			compress: false,
		)
	}

	return WsCheckOutcome(
		code: 0,
		subprotocol: protocol,
		message: "",
		compress: offer.found,
	)
}
