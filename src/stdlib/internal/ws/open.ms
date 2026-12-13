// ms: allow_effect ffi

// Opening a WebSocket session: dialing a server as a client, and accepting an upgrade
// on a server exchange.

import (
	Bytes, BytesBuilder from "@std/bytes.ms",
	HttpHeaders from "@std/net/http.ms",
	TlsOptions from "@std/net/tls.ms",
	Duration, nanoseconds from "@std/time.ms",

	msstd_net_connection_write_bytes,
	msstd_net_handle_close from "@std/internal/abi/net.ms",
	HeadParse from "@std/internal/http/h1_parse.ms",
	header_valid_name from "@std/internal/http/headers.ms",
	serve_exchange_hijack, serve_exchange_method, serve_exchange_reject_upgrade,
	serve_exchange_take_leftover,
	serve_exchange_upgrade_flags from "@std/internal/http/serve_ex.ms",
	NativeHandle, NativeNetwork, net_connection_read from "@std/internal/net/net.ms",
	net_connect from "@std/internal/net/rt.ms",
	tls_connect from "@std/internal/net/tls.ms",
	invalid_input from "@std/internal/runtime/errors.ms",
	clamp_int, monotonic_ns, nanos_left from "@std/internal/time/clock.ms",
	ParsedWsUrl, WsRequestFacts, ws_accept_request, ws_build_client_request,
	ws_check_response, ws_generate_key, ws_handshake_headers_valid,
	ws_parse_response_head, ws_parse_url,
	ws_rejected_response from "@std/internal/ws/handshake.ms",
	ws_shared_new from "@std/internal/ws/shared.ms",
	NativeWebSocket, WsExchangeRef, ws_guard_attach,
	ws_truncated_text from "@std/internal/ws/ws.ms",
)

WS_HEAD_LIMIT UInt := 1048576

// What a client names when it dials.
export type WsDialOptions {
	headers HttpHeaders
	subprotocols List[String]
	tls TlsOptions
	compression Bool
	max_message_bytes UInt?
	timeout_ns Int?
}

// What a server names when it accepts an upgrade.
export type WsUpgradeOptions {
	headers HttpHeaders
	allowed_origins, subprotocols List[String]
	max_message_bytes UInt?
}

fn time_left(start UInt, timeout_ns Int?) Duration? {
	if timeout_ns == null { return null }
	return nanoseconds(clamp_int(nanos_left(start, timeout_ns.to_uint64() or 0)))
}

fn connect(
	net &NativeNetwork, parsed &ParsedWsUrl, tls &TlsOptions, wait &Duration?
) NativeHandle! {
	if not parsed.secure { return net_connect(net, parsed.dial_address, wait) }

	tls_cfg := TlsOptions(
		server_name: parsed.tls_host.clone(), roots_pem: tls.roots_pem.clone(),
		certificate_pem: tls.certificate_pem.clone(),
		private_key_pem: tls.private_key_pem.clone(), alpn: ["http/1.1"],
		require_client_certificate: tls.require_client_certificate
	)
	return tls_connect(net, parsed.dial_address, tls_cfg, wait)
}

fn valid_subprotocols(subprotocols &List[String]) Bool {
	for proto in subprotocols {
		if not header_valid_name(proto.view_bytes()) { return false }
	}
	return true
}

fn valid_limit(max_message_bytes UInt?) Bool {
	return max_message_bytes == null or max_message_bytes > 0
}

// The URL the options dial, once the options are checked.
fn checked_url(url &String, options &WsDialOptions) ParsedWsUrl? {
	if not valid_limit(options.max_message_bytes) { return null }

	timeout := options.timeout_ns
	if timeout != null and timeout < 0 { return null }
	if not valid_subprotocols(options.subprotocols) { return null }
	if not ws_handshake_headers_valid(options.headers) { return null }

	return ws_parse_url(url)
}

// The server's response head, read from `conn`.
type ResponseHead {
	status Int
	fields HttpHeaders
	leftover Bytes
}

fn read_response_head(conn &NativeHandle, start UInt, budget Int?) ResponseHead! {
	var buf = BytesBuilder()

	while true {
		parsed := ws_parse_response_head(
			buf.view(0, buf.length()).clone(), WS_HEAD_LIMIT
		)

		if parsed.kind == HeadParse.Complete {
			cur := buf.view(0, buf.length()).clone()
			return ok(ResponseHead(
				status: parsed.status, fields: parsed.fields.clone(),
				leftover: cur.view(parsed.used, cur.length()).clone()
			))
		}

		if parsed.kind == HeadParse.Bad {
			return error(Error("malformed HTTP response", kind: "EIO"))
		}

		got := net_connection_read(conn, 8192, time_left(start, budget))?
		if got == null { return error(Error(ws_truncated_text(), kind: "EIO")) }

		buf.append_bytes(got)
	}
}

// What a successful client handshake settled.
type Handshaken {
	compress Bool
	subprotocol String
	leftover Bytes
}

// Sends the upgrade request over `conn` and checks the server's answer.
fn client_handshake(
	conn &NativeHandle, parsed &ParsedWsUrl, options &WsDialOptions, start UInt
) Handshaken! {
	budget := options.timeout_ns
	key := ws_generate_key()?
	req := ws_build_client_request(
		parsed, key, options.subprotocols, options.headers, options.compression
	)
	msstd_net_connection_write_bytes(conn, req, time_left(start, budget))?

	head := read_response_head(conn, start, budget)?
	checked := ws_check_response(head.status, head.fields, key, options.subprotocols)
	if checked.code != 0 { return error(Error(checked.message, kind: "EIO")) }

	return ok(Handshaken(
		compress: checked.compress, subprotocol: checked.subprotocol,
		leftover: head.leftover.clone()
	))
}

export fn ws_dial(
	net &NativeNetwork, url &String, options &WsDialOptions
) NativeWebSocket! {
	parsed := checked_url(url, options)
	if parsed == null { return error(invalid_input()) }

	start := monotonic_ns()
	conn := connect(net, parsed, options.tls, time_left(start, options.timeout_ns))?
	shaken := client_handshake(conn, parsed, options, start)

	if shaken.is_error() {
		msstd_net_handle_close(conn)
		return error(shaken.into_err())
	}

	sh := ws_shared_new(true)

	if sh == null {
		msstd_net_handle_close(conn)
		return error(Error("out of memory", kind: "EIO"))
	}

	done := shaken.get()
	return ok(NativeWebSocket(
		shared: sh, conn: conn, client: true, compress: done.compress,
		max_message_bytes: options.max_message_bytes,
		subprotocol: done.subprotocol.clone(), leftover: done.leftover.clone()
	))
}

fn upgrade_facts(exchange_addr, flags Int, hdrs &HttpHeaders) WsRequestFacts {
	hosts := hdrs.get_all("Host")
	return WsRequestFacts(
		method: serve_exchange_method(exchange_addr),
		host: if hosts.is_empty() { "" } else { hosts[0].clone() },
		tls: (flags / 2) % 2 == 1, http11: (flags / 4) % 2 == 1
	)
}

export fn ws_server_upgrade(
	exchange_addr Int, ws_ref &WsExchangeRef, options &WsUpgradeOptions
) NativeWebSocket! {
	if not valid_limit(options.max_message_bytes) { return error(invalid_input()) }

	flags := serve_exchange_upgrade_flags(exchange_addr)
	if flags % 2 == 0 or not valid_subprotocols(options.subprotocols) {
		return error(invalid_input())
	}

	accepted := ws_accept_request(
		upgrade_facts(exchange_addr, flags, options.headers), options.headers,
		options.allowed_origins, options.subprotocols
	)

	return match accepted {
		Rejected(status, message) => {
			serve_exchange_reject_upgrade(exchange_addr, ws_rejected_response(status))
			error(Error(message, kind: "EIO"))
		}
		Accepted(subprotocol, response) => {
			ws_server_attach(exchange_addr, ws_ref, options, subprotocol, response)
		}
	}
}

fn ws_server_attach(
	exchange_addr Int, ws_ref &WsExchangeRef, options &WsUpgradeOptions,
	subprotocol String, response &Bytes
) NativeWebSocket! {
	conn := serve_exchange_hijack(exchange_addr, response)?
	leftover := serve_exchange_take_leftover(exchange_addr)
	sh := ws_shared_new(false)

	if sh == null {
		msstd_net_handle_close(conn)
		return error(Error("out of memory", kind: "EIO"))
	}

	ws_guard_attach(ws_ref, sh)
	return ok(NativeWebSocket(
		shared: sh, conn: conn, client: false, compress: false,
		max_message_bytes: options.max_message_bytes, subprotocol: subprotocol,
		leftover: leftover
	))
}
