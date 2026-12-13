// ms: allow_effect ffi

// A WebSocket session over a connection: sending and receiving messages, answering
// pings, and closing. The frame codec is in `ws/codec.ms` and `ws/frame.ms`, the state
// shared by a session's handles in `ws/shared.ms`, and opening a session in
// `ws/open.ms`.

import (
	Bytes from "@std/bytes.ms",
	Ptr from "@std/c.ms",
	is_valid from "@std/data/utf8.ms",
	ReadStream, WriteStream from "@std/io/io.ms",
	WebSocket, WebSocketKind, WebSocketMessage from "@std/net/websocket.ms",
	Duration, nanoseconds from "@std/time.ms",

	ms_serve_int_to_ptr, msstd_net_connection_is_closed,
	msstd_net_connection_write_bytes, msstd_net_handle_alias,
	msstd_net_handle_close from "@std/internal/abi/net.ms",
	serve_exchange_hijacked, serve_exchange_set_ws_shared,
	serve_exchange_ws_shared from "@std/internal/http/serve_ex.ms",
	serve_addr_to_int from "@std/internal/http/serve_types.ms",
	NativeHandle, net_connection_read from "@std/internal/net/net.ms",
	I64_MAX from "@std/internal/runtime/count.ms",
	invalid_data, invalid_input, limit_exceeded,
	resource_closed from "@std/internal/runtime/errors.ms",
	WsDecError, WsDecoder, WsEvent, new_ws_decoder from "@std/internal/ws/codec.ms",
	WS_CLOSE_ABNORMAL, WS_CLOSE_GOING_AWAY, WS_CLOSE_INVALID_PAYLOAD,
	WS_CLOSE_MESSAGE_TOO_BIG, WS_CLOSE_NORMAL, WS_OP_BINARY, WS_OP_CLOSE, WS_OP_PING,
	WS_OP_PONG, WS_OP_TEXT, ws_close_error_text, ws_encode_control, ws_encode_message,
	ws_format_close, ws_protocol_error_payload from "@std/internal/ws/frame.ms",
	FlushGuard, ReadGuard, WsShared, kind_code_of, lock_of, map_write_error,
	next_queued_chunk, remember_write_fault, ws_mark_close_sent, ws_shared_adjust,
	ws_shared_begin_read, ws_shared_drop_handle, ws_shared_enqueue,
	ws_shared_mark_closed, ws_shared_mark_failed, ws_shared_release,
	ws_shield_enter from "@std/internal/ws/shared.ms",
)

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
	client, compress, has_limit Bool
	max_message_bytes UInt
	subprotocol String
	leftover Bytes
	shared Ptr[WsShared]?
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
	limit := if native.has_limit { native.max_message_bytes } else { I64_MAX }
	var dec = new_ws_decoder(
		not native.client, native.compress, native.has_limit, limit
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
		compress: native.compress, has_limit: native.has_limit,
		max_message_bytes: native.max_message_bytes,
		subprotocol: native.subprotocol.clone(), leftover: Bytes([])
	)
}

export fn ws_session_send(native &NativeWebSocket, data &Bytes, text Bool) Void! {
	sh := native.shared
	if sh == null or ws_session_ended(sh, native.conn) {
		return error(resource_closed())
	}
	if native.has_limit and data.length() > native.max_message_bytes {
		return error(limit_exceeded())
	}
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
