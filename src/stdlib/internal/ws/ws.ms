// ms: allow_effect ffi

import (
	Bytes, BytesBuilder from "@std/bytes.ms",
	Ptr from "@std/c.ms",
	is_valid from "@std/data/utf8.ms",
	ReadStream, WriteStream from "@std/io/io.ms",
	HttpHeaders from "@std/net/http.ms",
	TlsOptions from "@std/net/tls.ms",
	WebSocket, WebSocketKind, WebSocketMessage from "@std/net/websocket.ms",
	Duration, nanoseconds from "@std/time.ms",

	ms_serve_int_to_ptr, msstd_net_connection_is_closed,
	msstd_net_connection_write_bytes, msstd_net_handle_alias,
	msstd_net_handle_close from "@std/internal/abi/net.ms",
	HeadParse from "@std/internal/http/h1_parse.ms",
	header_valid_name from "@std/internal/http/headers.ms",
	serve_exchange_hijack, serve_exchange_hijacked, serve_exchange_method,
	serve_exchange_reject_upgrade, serve_exchange_set_ws_shared,
	serve_exchange_take_leftover, serve_exchange_upgrade_flags,
	serve_exchange_ws_shared from "@std/internal/http/serve_ex.ms",
	serve_addr_to_int from "@std/internal/http/serve_types.ms",
	NativeHandle, NativeNetwork, net_connection_read from "@std/internal/net/net.ms",
	net_connect from "@std/internal/net/rt.ms",
	tls_connect from "@std/internal/net/tls.ms",
	invalid_data, invalid_input, limit_exceeded,
	resource_closed from "@std/internal/runtime/errors.ms",
	clamp_int, monotonic_ns, nanos_left from "@std/internal/time/clock.ms",
	WS_CLOSE_ABNORMAL, WS_CLOSE_GOING_AWAY, WS_CLOSE_INVALID_PAYLOAD,
	WS_CLOSE_MESSAGE_TOO_BIG, WS_CLOSE_NORMAL, WS_OP_BINARY, WS_OP_CLOSE, WS_OP_PING,
	WS_OP_PONG, WS_OP_TEXT, WsDecError, WsDecoder, WsEvent, new_ws_decoder,
	ws_close_error_text, ws_encode_control, ws_encode_message, ws_format_close,
	ws_protocol_error_payload from "@std/internal/ws/codec.ms",
	ParsedWsUrl, WsRequestFacts, ws_accept_request, ws_build_client_request,
	ws_check_response, ws_generate_key, ws_handshake_headers_valid,
	ws_parse_response_head, ws_parse_url,
	ws_rejected_response from "@std/internal/ws/handshake.ms",
	FlushGuard, ReadGuard, WsShared, kind_code_of, lock_of, map_write_error,
	next_queued_chunk, remember_write_fault, ws_mark_close_sent, ws_shared_adjust,
	ws_shared_begin_read, ws_shared_drop_handle, ws_shared_enqueue,
	ws_shared_mark_closed, ws_shared_mark_failed, ws_shared_new, ws_shared_release,
	ws_shield_enter from "@std/internal/ws/shared.ms",
)

// A WebSocket session over a connection: sending and receiving messages, answering
// pings, and closing. The frame codec is in `ws/codec.ms` and `ws/frame.ms`, the state
// shared by a session's handles in `ws/shared.ms`, and opening a session in
// `ws/open.ms`.

WS_CONTROL_WRITE_NS := 1000000000
WS_CLOSE_WRITE_NS := 100000000

export fn ws_truncated_text() String {
	return "connection closed before the exchange completed"
}

export type WsExchangeRef {
	exchange_addr Int
}

type WsExchangeGuard {
	exchange_addr Int
}

fn move WsExchangeGuard.close() Void! {
	addr := self.exchange_addr
	self.exchange_addr = 0
	if addr == 0 { return }

	sh_addr := serve_exchange_ws_shared(addr)
	if sh_addr == 0 { return }

	serve_exchange_set_ws_shared(addr, 0)

	s Ptr[WsShared] := ms_serve_int_to_ptr(sh_addr)
	close_hijacked(s, addr)
	ws_shared_release(s)
}

export type NativeWebSocket {
	conn NativeHandle
	client, compress Bool
	subprotocol String
	leftover Bytes
	shared Ptr[WsShared]?
	// Largest message in bytes; null for no limit.
	max_message_bytes UInt?
}

fn move NativeWebSocket.close() Void! {
	sh := self.shared
	self.shared = null
	if sh != null { ws_shared_release_handle(sh, self.conn) }
}

fn ws_shared_release_handle(sh Ptr[WsShared], conn &NativeHandle) Void {
	if ws_shared_drop_handle(sh) { ws_close_session(sh, conn) }
	ws_shared_release(sh)
}

fn close_hijacked(sh Ptr[WsShared], exchange_addr Int) Void {
	if res := serve_exchange_hijacked(exchange_addr) {
		if res != null { ws_close_session(sh, res) }
	}
}

export fn ws_guard_new(exchange_addr Int) WsExchangeGuard {
	return WsExchangeGuard(exchange_addr: exchange_addr)
}

export fn ws_guard_ptr(guard &WsExchangeGuard) WsExchangeRef {
	return WsExchangeRef(exchange_addr: guard.exchange_addr)
}

export fn ws_guard_close_now(ws_ref &WsExchangeRef, exchange_addr Int) Void {
	if exchange_addr == 0 { return }

	sh_addr := serve_exchange_ws_shared(exchange_addr)
	if sh_addr == 0 { return }

	s Ptr[WsShared] := ms_serve_int_to_ptr(sh_addr)
	close_hijacked(s, exchange_addr)
}

// Ties the shared state to the exchange so closing the exchange closes the session.
export fn ws_guard_attach(ws_ref &WsExchangeRef, sh Ptr[WsShared]) Void {
	addr := ws_ref.exchange_addr
	if addr == 0 { return }

	ws_shared_adjust(sh, 1, 0)
	serve_exchange_set_ws_shared(addr, serve_addr_to_int(sh.address()))
}

// Writes `wire` to the connection, or queues it behind the task that is already
// writing. A write that fails is remembered and fails every later write.
fn ws_session_write(
	sh Ptr[WsShared], conn &NativeHandle, wire &Bytes, timeout_ns Int,
	on_timeout &String
) Void! {
	busy := ws_shared_enqueue(sh, wire)?
	if busy { return ok() }

	var guard = FlushGuard(shared: sh, active: true)
	budget Duration? := if timeout_ns >= 0 { nanoseconds(timeout_ns) } else { null }

	while true {
		chunk := next_queued_chunk(sh)

		if chunk == null {
			guard.active = false
			return ok()
		}

		res := msstd_net_connection_write_bytes(conn, chunk, budget)

		if res.is_error() {
			mapped := map_write_error(res.err(), on_timeout)
			remember_write_fault(sh, kind_code_of(mapped), mapped.message)
			guard.active = false
			return error(mapped)
		}
	}
}

fn ws_session_ended(sh Ptr[WsShared], conn &NativeHandle) Bool {
	s := sh.read()
	return s.closed != 0 or s.failed != 0 or msstd_net_connection_is_closed(conn)
}

fn ws_session_fail(sh Ptr[WsShared], conn &NativeHandle) Void {
	ws_shared_mark_failed(sh)
	msstd_net_handle_close(conn)
}

// Sends the normal close frame, if the connection is still open.
fn send_goodbye(sh Ptr[WsShared], conn &NativeHandle) Void {
	if msstd_net_connection_is_closed(conn) { return }

	payload := ws_format_close(WS_CLOSE_NORMAL, Bytes([]))
	frame := ws_encode_control(WS_OP_CLOSE, payload, sh.read().client)
	if frame == null { return }

	void ws_session_write(sh, conn, frame, WS_CLOSE_WRITE_NS, "")
	ws_mark_close_sent(sh)
}

fn ws_close_session(sh Ptr[WsShared], conn &NativeHandle) Void {
	if not ws_shared_mark_closed(sh) { return }

	shield := ws_shield_enter()
	send_goodbye(sh, conn)
	msstd_net_handle_close(conn)
}

fn ws_session_control(
	native &NativeWebSocket, opcode Int, payload &Bytes, timeout_ns Int,
	on_timeout &String
) Void! {
	sh := native.shared
	if sh == null { return error(resource_closed()) }

	frame := ws_encode_control(opcode, payload, native.client)
	if frame == null { return error(invalid_input()) }

	ws_session_write(sh, native.conn, frame, timeout_ns, on_timeout)?
	if opcode == WS_OP_CLOSE { ws_mark_close_sent(sh) }
}

fn ws_send_close(
	native &NativeWebSocket, code Int, reason &Bytes, timeout_ns Int
) Void {
	payload := ws_format_close(code, reason)
	void ws_session_control(native, WS_OP_CLOSE, payload, timeout_ns, "")
}

export fn ws_decoder_new(native &NativeWebSocket) WsDecoder {
	var dec = new_ws_decoder(
		not native.client, native.compress, native.max_message_bytes
	)
	if not native.leftover.is_empty() { dec.push(native.leftover) }
	return dec
}

export fn ws_session_subprotocol(native &NativeWebSocket) String {
	return native.subprotocol.clone()
}

export fn ws_session_share(native &NativeWebSocket) NativeWebSocket {
	sh := native.shared
	if sh != null { ws_shared_adjust(sh, 1, 1) }
	return NativeWebSocket(
		shared: sh, conn: msstd_net_handle_alias(native.conn), client: native.client,
		compress: native.compress, max_message_bytes: native.max_message_bytes,
		subprotocol: native.subprotocol.clone(), leftover: Bytes([])
	)
}

export fn ws_session_send(native &NativeWebSocket, data &Bytes, text Bool) Void! {
	sh := native.shared
	if sh == null or ws_session_ended(sh, native.conn) {
		return error(resource_closed())
	}

	limit := native.max_message_bytes
	if limit != null and data.length() > limit { return error(limit_exceeded()) }
	if text and not is_valid(data) { return error(invalid_data()) }

	wire := ws_encode_message(
		if text { WS_OP_TEXT } else { WS_OP_BINARY }, data, native.client,
		native.compress
	)
	if wire == null {
		return error(Error("no random bytes for the masking key", kind: "EIO"))
	}

	return ws_session_write(sh, native.conn, wire, -1, "")
}

export fn ws_session_ping(native &NativeWebSocket, data &Bytes) Void! {
	sh := native.shared
	if sh == null or ws_session_ended(sh, native.conn) {
		return error(resource_closed())
	}

	return ws_session_control(
		native, WS_OP_PING, data, WS_CONTROL_WRITE_NS, "i/o timeout"
	)
}

// Ends a receive that failed with `cause`; a session this side already closed reports
// closed instead.
fn finish_receive(native &NativeWebSocket, cause Error) Error {
	sh := native.shared
	if sh == null { return resource_closed() }

	local := sh.read().closed != 0 or msstd_net_connection_is_closed(native.conn)
	ws_session_fail(sh, native.conn)
	if local { return resource_closed() }

	return cause
}

// The text of an I/O failure while receiving: truncation inside a message.
fn io_failure(native &NativeWebSocket, cause &Error, body Bool) Error {
	if cause.kind != "EIO" {
		return finish_receive(native, Error(ws_truncated_text(), kind: "EIO"))
	}

	msg := if body { ws_truncated_text() } else { cause.message.clone() }
	return finish_receive(native, Error(msg, kind: "EIO"))
}

fn answer_ping(native &NativeWebSocket, body Bool, payload &Bytes) Void! {
	res := ws_session_control(native, WS_OP_PONG, payload, WS_CONTROL_WRITE_NS, "")
	if res.is_ok() { return ok() }

	cause := res.err()
	if cause.kind == "ETIMEDOUT" { return ok() }
	if cause.kind == "EIO" and cause.message == "websocket: close sent" {
		return ok()
	}

	return error(io_failure(native, cause, body))
}

// Replies to a protocol or limit failure the decoder found, and builds the error.
fn handle_decode_error(native &NativeWebSocket, derr &WsDecError) Error {
	match derr.kind {
		Protocol => {
			payload := ws_protocol_error_payload(derr.text)
			void ws_session_control(
				native, WS_OP_CLOSE, payload, WS_CONTROL_WRITE_NS, ""
			)
			if derr.body { return finish_receive(native, truncated()) }

			return finish_receive(native, Error(f"websocket: {derr.text}", kind: "EIO"))
		}
		Limit => {
			if derr.reply_close {
				ws_send_close(
					native, WS_CLOSE_MESSAGE_TOO_BIG, Bytes([]), WS_CONTROL_WRITE_NS
				)
			}
			if derr.body { return finish_receive(native, truncated()) }

			return finish_receive(native, limit_exceeded())
		}
		InvalidPayload => {
			ws_send_close(
				native, WS_CLOSE_INVALID_PAYLOAD, Bytes([]), WS_CONTROL_WRITE_NS
			)
			return finish_receive(native, invalid_data())
		}
		Overflow => return finish_receive(native, limit_exceeded())
		Corrupt => return finish_receive(native, truncated())
	}
}

fn truncated() Error {
	return Error(ws_truncated_text(), kind: "EIO")
}

// Reads more bytes into the decoder, or fails the session.
fn read_more(native &NativeWebSocket, var decoder &WsDecoder) Void! {
	body := decoder.in_message()
	got := net_connection_read(native.conn, null, null)

	if got.is_error() {
		cause := got.err()
		if cause.kind == "EBADF" {
			return error(finish_receive(native, resource_closed()))
		}

		return error(io_failure(native, cause, body))
	}

	chunk := got.get()

	if chunk == null {
		msg := if body {
			ws_truncated_text()
		} else {
			ws_close_error_text(WS_CLOSE_ABNORMAL, "unexpected EOF".to_bytes())
		}
		return error(finish_receive(native, Error(msg, kind: "EIO")))
	}

	decoder.push(chunk)
}

// A received message that is not valid text fails the session.
fn reject_invalid_text(native &NativeWebSocket) Error {
	sh := native.shared
	if sh != null { ws_shared_mark_failed(sh) }
	ws_send_close(native, WS_CLOSE_INVALID_PAYLOAD, Bytes([]), WS_CLOSE_WRITE_NS)
	msstd_net_handle_close(native.conn)
	return invalid_data()
}

// What a decoded event asks the receive loop to do: stop with `message` (null for a
// clean close) or read on.
type ReceiveStep {
	done Bool
	message WebSocketMessage?
}

fn read_on() ReceiveStep {
	return ReceiveStep(done: false, message: null)
}

fn on_close(native &NativeWebSocket, code Int, data &Bytes, in_body Bool) ReceiveStep! {
	ws_send_close(native, code, Bytes([]), WS_CONTROL_WRITE_NS)

	clean := code == WS_CLOSE_NORMAL or code == WS_CLOSE_GOING_AWAY
	sh := native.shared

	if sh != null and clean and not in_body {
		ws_session_fail(sh, native.conn)
		return ok(ReceiveStep(done: true, message: null))
	}

	msg := if in_body { ws_truncated_text() } else { ws_close_error_text(code, data) }
	return error(finish_receive(native, Error(msg, kind: "EIO")))
}

fn handle_event(native &NativeWebSocket, ev &WsEvent, in_body Bool) ReceiveStep! {
	match ev {
		Message(text, data) => {
			if text and not is_valid(data) {
				return error(reject_invalid_text(native))
			}

			message := WebSocketMessage(
				data.clone(),
				if text { WebSocketKind.Text } else { WebSocketKind.Binary }
			)
			return ok(ReceiveStep(done: true, message: message))
		}
		Ping(data) => {
			answer_ping(native, in_body, data)?
			return ok(read_on())
		}
		Pong => return ok(read_on())
		Close(code, data) => return on_close(native, code, data, in_body)
	}
}

fn receive_loop(native &NativeWebSocket, var decoder &WsDecoder) WebSocketMessage?! {
	while true {
		polled := decoder.poll()
		in_body := decoder.in_message()

		match polled {
			Wait => read_more(native, decoder)?
			Fault(fault) => return error(handle_decode_error(native, fault))
			Event(event) => {
				step := handle_event(native, event, in_body)?
				if step.done { return ok(step.message) }
			}
		}
	}
}

export fn ws_session_receive(
	native &NativeWebSocket, var decoder &WsDecoder
) WebSocketMessage?! {
	sh := native.shared
	if sh == null or ws_session_ended(sh, native.conn) {
		return error(resource_closed())
	}
	if lock_of(sh) == null { return error(resource_closed()) }
	if not ws_shared_begin_read(sh) {
		return error(Error("websocket: concurrent receive", kind: "EIO"))
	}

	rguard := ReadGuard(shared: sh, active: true)
	return receive_loop(native, decoder)
}

type WebSocketSource {
	native NativeWebSocket
	decoder WsDecoder
}

fn var WebSocketSource.next() WebSocketMessage?! {
	return ws_session_receive(self.native, self.decoder)
}

fn move WebSocketSource.close() Void! {
	return self.native.close()
}

type WebSocketSink {
	native NativeWebSocket
}

fn var WebSocketSink.write(value WebSocketMessage) Void! {
	return match value.kind {
		Text => ws_session_send(self.native, value.data, true)
		Binary => ws_session_send(self.native, value.data, false)
		Ping => ws_session_ping(self.native, value.data)
	}
}

fn var WebSocketSink.flush() Void! {
	return ok()
}

fn move WebSocketSink.close() Void! {
	return self.native.close()
}

// Wraps a native WebSocket into a `WebSocket`.
export fn web_socket_from(native NativeWebSocket) WebSocket {
	subprotocol := ws_session_subprotocol(native)
	decoder := ws_decoder_new(native)
	other := ws_session_share(native)
	return WebSocket(
		input: ReadStream[WebSocketMessage](WebSocketSource(native, decoder)),
		output: WriteStream[WebSocketMessage](WebSocketSink(other)),
		subprotocol: subprotocol
	)
}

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
