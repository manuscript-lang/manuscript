// ms: allow_effect ffi

// WebSocket connections: opening one as a client (`ws_dial`), upgrading a server
// exchange (`ws_server_upgrade`), and the guard that closes a hijacked exchange. The
// wire format, decoder, handshake and session live in the `ws_*` modules.

import (
	Bytes, BytesBuilder from "@std/bytes.ms",
	Ptr from "@std/c.ms",
	HttpHeaders from "@std/net/http.ms",
	TlsOptions from "@std/net/tls.ms",
	WebSocketOptions from "@std/net/websocket.ms",
	Duration, nanoseconds from "@std/time.ms",

	invalid_input from "@std/internal/errors.ms",
	ms_serve_int_to_ptr from "@std/internal/http.ms",
	header_valid_name from "@std/internal/http_headers.ms",
	serve_exchange_hijack,
	serve_exchange_hijacked,
	serve_exchange_method,
	serve_exchange_reject_upgrade,
	serve_exchange_set_ws_shared,
	serve_exchange_take_leftover,
	serve_exchange_upgrade_flags,
	serve_exchange_ws_shared from "@std/internal/http_serve_ex.ms",
	serve_addr_to_int from "@std/internal/http_serve_types.ms",
	NativeConnection,
	NativeNetwork,
	msstd_net_connection_close,
	msstd_net_connection_read,
	msstd_net_connection_write_bytes from "@std/internal/net.ms",
	net_connect from "@std/internal/net_rt.ms",
	tls_connect from "@std/internal/net_tls.ms",
	ParsedWsUrl,
	WsClientRequest,
	WsUpgradePolicy,
	WsUpgradeRequest,
	ws_accept_request,
	ws_build_client_request,
	ws_generate_key,
	ws_handshake_headers_valid,
	ws_parse_url,
	ws_rejected_response from "@std/internal/ws_handshake.ms",
	ws_check_response, ws_parse_response_head from "@std/internal/ws_handshake_resp.ms",
	NativeWebSocket,
	WsTerms,
	open_session,
	ws_close_session from "@std/internal/ws_session.ms",
	WsShared,
	ws_shared_add_ref,
	ws_shared_new,
	ws_shared_release from "@std/internal/ws_shared.ms",
	WS_HEAD_LIMIT, ws_truncated_text from "@std/internal/ws_wire.ms",
)

extern fn ms_sys_monotonic_ns() Int

export type WsExchangeRef {
	exchange_addr Int
}

export type WsExchangeGuard {
	exchange_addr Int
}

fn move WsExchangeGuard.close() Void! {
	addr := self.exchange_addr
	self.exchange_addr = 0

	if addr != 0 {
		sh_addr := serve_exchange_ws_shared(addr)

		if sh_addr != 0 {
			serve_exchange_set_ws_shared(addr, 0)

			s Ptr[WsShared] := ms_serve_int_to_ptr(sh_addr)
			close_hijacked(s, addr)
			ws_shared_release(s)
		}
	}
}

fn close_hijacked(sh Ptr[WsShared], exchange_addr Int) Void {
	if res := serve_exchange_hijacked(exchange_addr) {
		if res != null { ws_close_session(sh, res) }
	}
}

export fn ws_guard_new(exchange_addr Int) WsExchangeGuard {
	return WsExchangeGuard(exchange_addr: exchange_addr)
}

export fn ws_guard_ptr(guard WsExchangeGuard) WsExchangeRef {
	return WsExchangeRef(exchange_addr: guard.exchange_addr)
}

export fn ws_guard_close_now(ws_ref WsExchangeRef, exchange_addr Int) Void {
	if exchange_addr == 0 { return }

	sh_addr := serve_exchange_ws_shared(exchange_addr)

	if sh_addr != 0 {
		s Ptr[WsShared] := ms_serve_int_to_ptr(sh_addr)
		close_hijacked(s, exchange_addr)
	}
}

fn ws_guard_attach(ws_ref WsExchangeRef, sh Ptr[WsShared]) Void {
	addr := ws_ref.exchange_addr
	if addr == 0 { return }

	if ws_shared_add_ref(sh) {
		serve_exchange_set_ws_shared(addr, serve_addr_to_int(sh.address()))
	}
}

fn protocols_valid(subprotocols List[String]) Bool {
	for proto in subprotocols {
		if not header_valid_name(proto.view_bytes()) { return false }
	}
	return true
}

fn out_of_memory() Error {
	return Error("out of memory", kind: "EIO")
}

// The time left of a connect-and-handshake budget; a negative budget never runs out.
type Deadline {
	start, budget Int
}

fn Deadline.left() Duration? {
	if self.budget < 0 { return null }

	left := self.budget - (ms_sys_monotonic_ns() - self.start)
	return nanoseconds(if left > 0 { left } else { 0 })
}

fn ws_dial_connect(
	net NativeNetwork, parsed ParsedWsUrl, tls TlsOptions, wait Duration?
) NativeConnection! {
	if parsed.secure {
		tls_cfg := TlsOptions(
			server_name: parsed.tls_host.clone(), roots_pem: tls.roots_pem.clone(),
			certificate_pem: tls.certificate_pem.clone(),
			private_key_pem: tls.private_key_pem.clone(), alpn: ["http/1.1"],
			require_client_certificate: tls.require_client_certificate
		)
		return tls_connect(net, parsed.dial_address, tls_cfg, wait)
	}

	return net_connect(net, parsed.dial_address, wait)
}

// Checks the options of a dial and parses the URL.
fn validate_dial(url String, options WebSocketOptions, timeout_ns Int?) ParsedWsUrl! {
	max_bytes := options.max_message_bytes
	if max_bytes != null and max_bytes <= 0 { return error(invalid_input()) }
	if timeout_ns != null and timeout_ns < 0 { return error(invalid_input()) }

	parsed := ws_parse_url(url)
	if parsed == null { return error(invalid_input()) }
	if not protocols_valid(options.subprotocols) { return error(invalid_input()) }
	if not ws_handshake_headers_valid(options.headers) {
		return error(invalid_input())
	}

	return ok(parsed)
}

// The status, headers and unread bytes of a handshake response.
type ResponseHead {
	status Int
	fields HttpHeaders
	leftover Bytes
}

fn read_response_head(conn NativeConnection, deadline Deadline) ResponseHead! {
	var buf = BytesBuilder()

	while true {
		parsed_head := ws_parse_response_head(
			buf.view(0, buf.length()).clone(), WS_HEAD_LIMIT
		)

		if parsed_head.kind == 1 {
			cur := buf.view(0, buf.length()).clone()
			leftover := cur.view(parsed_head.used, cur.length()).clone()
			status := parsed_head.status
			return ok(ResponseHead(
				status: status, fields: parsed_head.fields.clone(), leftover: leftover
			))
		}

		if parsed_head.kind == 2 {
			return error(Error("malformed HTTP response", kind: "EIO"))
		}

		read_res := msstd_net_connection_read(conn, 8192, deadline.left())
		if read_res.is_error() { return error(read_res.err().clone()) }

		chunk := read_res.get()
		if chunk == null { return error(Error(ws_truncated_text(), kind: "EIO")) }

		buf.append_bytes(chunk)
	}
}

// What the server agreed to in its response, and the bytes read past it.
type DialAgreement {
	compress Bool
	subprotocol String
	leftover Bytes
}

// Sends the opening request and checks the response; the caller closes the connection
// on an error.
fn dial_handshake(
	conn NativeConnection, parsed ParsedWsUrl, options WebSocketOptions,
	deadline Deadline
) DialAgreement! {
	key_res := ws_generate_key()
	if key_res.is_error() { return error(key_res.err().clone()) }

	key := key_res.get()
	req := ws_build_client_request(
		WsClientRequest(
			target: parsed.target.clone(), host: parsed.authority.clone(),
			key: key.clone(), subprotocols: options.subprotocols.clone(),
			compression: options.compression
		),
		options.headers,
	)
	wres := msstd_net_connection_write_bytes(conn, req, deadline.left())
	if wres.is_error() { return error(wres.err().clone()) }

	head := read_response_head(conn, deadline)?
	checked := ws_check_response(head.status, head.fields, key, options.subprotocols)
	if checked.code != 0 { return error(Error(checked.message.clone(), kind: "EIO")) }

	return ok(DialAgreement(
		compress: checked.compress, subprotocol: checked.subprotocol.clone(),
		leftover: head.leftover.clone()
	))
}

export fn ws_dial(
	net NativeNetwork, url String, options WebSocketOptions, timeout_ns Int?
) NativeWebSocket! {
	parsed := validate_dial(url, options, timeout_ns)?
	deadline := Deadline(start: ms_sys_monotonic_ns(), budget: timeout_ns or -1)
	conn := ws_dial_connect(net, parsed, options.tls, deadline.left())?
	agreed := dial_handshake(conn, parsed, options, deadline)

	if agreed.is_error() {
		msstd_net_connection_close(conn)
		return error(agreed.err().clone())
	}

	sh := ws_shared_new(true)

	if sh == null {
		msstd_net_connection_close(conn)
		return error(out_of_memory())
	}

	got := agreed.get()
	terms := WsTerms(
		client: true, compress: got.compress, subprotocol: got.subprotocol.clone(),
		max_message_bytes: options.max_message_bytes
	)
	return ok(open_session(sh, conn, terms, got.leftover.clone()))
}

// Checks the policy of an upgrade and the exchange's flags, which hold the upgrade
// bits.
fn validate_upgrade(exchange_addr Int, policy WsUpgradePolicy) Int! {
	max_bytes := policy.max_message_bytes
	if max_bytes != null and max_bytes <= 0 { return error(invalid_input()) }

	flags := serve_exchange_upgrade_flags(exchange_addr)
	if flags % 2 == 0 { return error(invalid_input()) }
	if not protocols_valid(policy.subprotocols) { return error(invalid_input()) }

	return ok(flags)
}

export fn ws_server_upgrade(
	exchange_addr Int, hdrs HttpHeaders, policy WsUpgradePolicy, ws_ref WsExchangeRef
) NativeWebSocket! {
	flags := validate_upgrade(exchange_addr, policy)?
	hosts := hdrs.get_all("Host")
	req := WsUpgradeRequest(
		method: serve_exchange_method(exchange_addr),
		host: if hosts.is_empty() { "" } else { hosts[0].clone() },
		tls: (flags / 2) % 2 == 1, http11: (flags / 4) % 2 == 1
	)
	outcome := ws_accept_request(req, hdrs, policy)

	if not outcome.ok {
		serve_exchange_reject_upgrade(
			exchange_addr, ws_rejected_response(outcome.status)
		)
		return error(Error(outcome.message.clone(), kind: "EIO"))
	}

	conn := serve_exchange_hijack(exchange_addr, outcome.response)?
	leftover := serve_exchange_take_leftover(exchange_addr)
	sh := ws_shared_new(false)

	if sh == null {
		msstd_net_connection_close(conn)
		return error(out_of_memory())
	}

	ws_guard_attach(ws_ref, sh)

	terms := WsTerms(
		client: false, compress: outcome.compress,
		subprotocol: outcome.subprotocol.clone(),
		max_message_bytes: policy.max_message_bytes
	)
	return ok(open_session(sh, conn, terms, leftover))
}
