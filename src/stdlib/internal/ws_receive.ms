// ms: allow_effect ffi

// Receiving on a WebSocket session: reading frames off the connection, answering pings,
// and ending the session on a close frame or a protocol failure.

import (
	Bytes from "@std/bytes.ms",
	Ptr from "@std/c.ms",
	is_valid from "@std/data/utf8.ms",
	RawWebSocketMessage from "@std/net/websocket.ms",

	invalid_data, limit_exceeded, resource_closed from "@std/internal/errors.ms",
	NativeConnection,
	msstd_net_connection_close,
	msstd_net_connection_is_closed,
	msstd_net_connection_read from "@std/internal/net.ms",
	DEC_ERR_INVALID_PAYLOAD,
	DEC_ERR_LIMIT,
	DEC_ERR_OVERFLOW,
	DEC_ERR_PROTOCOL,
	EV_CLOSE,
	EV_MESSAGE,
	EV_PING,
	POLL_ERROR,
	POLL_WAIT,
	WsDecError,
	WsDecoder,
	WsEvent,
	new_decoder from "@std/internal/ws_decode.ms",
	NativeWebSocket,
	ws_send_close,
	ws_session_control,
	ws_session_ended,
	ws_session_fail from "@std/internal/ws_session.ms",
	ReadGuard,
	WsShared,
	ws_shared_begin_read,
	ws_shared_mark_failed from "@std/internal/ws_shared.ms",
	WS_CLOSE_ABNORMAL,
	WS_CLOSE_GOING_AWAY,
	WS_CLOSE_INVALID_PAYLOAD,
	WS_CLOSE_MESSAGE_TOO_BIG,
	WS_CLOSE_NORMAL,
	WS_CLOSE_WRITE_NS,
	WS_CONTROL_WRITE_NS,
	WS_OP_CLOSE,
	WS_OP_PONG,
	ws_close_error_text,
	ws_protocol_error_payload,
	ws_truncated_text from "@std/internal/ws_wire.ms",
)

export fn ws_decoder_new(native NativeWebSocket) WsDecoder {
	var dec = new_decoder(
		not native.client, native.compress, native.has_limit, native.max_message_bytes
	)
	if not native.leftover.is_empty() { dec.push(native.leftover) }
	return dec
}

fn finish_receive(sh Ptr[WsShared], conn NativeConnection, move cause Error) Error {
	local := sh.read().closed != 0 or msstd_net_connection_is_closed(conn)
	ws_session_fail(sh, conn)
	if local { return resource_closed() }

	return cause
}

fn truncated_error() Error {
	return Error(ws_truncated_text(), kind: "EIO")
}

fn answer_ping(
	native NativeWebSocket, sh Ptr[WsShared], body Bool, payload Bytes
) Void! {
	res := ws_session_control(native, WS_OP_PONG, payload, WS_CONTROL_WRITE_NS, "")
	if res.is_ok() { return ok() }

	cause := res.err()
	ek := cause.kind.clone() or ""
	if ek == "ETIMEDOUT" or (ek == "EIO" and cause.message == "websocket: close sent") {
		return ok()
	}

	if ek == "EIO" {
		msg := if body { ws_truncated_text() } else { cause.message.clone() }
		return error(finish_receive(sh, native.conn, Error(msg, kind: "EIO")))
	}

	return error(finish_receive(sh, native.conn, truncated_error()))
}

fn handle_decode_error(
	native NativeWebSocket, sh Ptr[WsShared], derr WsDecError
) Error {
	var cause = truncated_error()

	if derr.kind == DEC_ERR_PROTOCOL {
		payload := ws_protocol_error_payload(derr.text)
		void ws_session_control(native, WS_OP_CLOSE, payload, WS_CONTROL_WRITE_NS, "")
		if not derr.body { cause = Error(f"websocket: {derr.text}", kind: "EIO") }
	} else if derr.kind == DEC_ERR_LIMIT {
		if derr.reply_close {
			ws_send_close(
				native, WS_CLOSE_MESSAGE_TOO_BIG, Bytes([]), WS_CONTROL_WRITE_NS
			)
		}
		if not derr.body { cause = limit_exceeded() }
	} else if derr.kind == DEC_ERR_INVALID_PAYLOAD {
		ws_send_close(native, WS_CLOSE_INVALID_PAYLOAD, Bytes([]), WS_CONTROL_WRITE_NS)
		cause = invalid_data()
	} else if derr.kind == DEC_ERR_OVERFLOW {
		cause = limit_exceeded()
	}

	return finish_receive(sh, native.conn, cause)
}

// The failure of a read that returned an error.
fn read_failure(
	native NativeWebSocket, sh Ptr[WsShared], cause Error, body Bool
) Error {
	ek := cause.kind.clone() or ""
	if ek == "EBADF" { return finish_receive(sh, native.conn, resource_closed()) }

	if ek == "EIO" {
		msg := if body { ws_truncated_text() } else { cause.message.clone() }
		return finish_receive(sh, native.conn, Error(msg, kind: "EIO"))
	}

	return finish_receive(sh, native.conn, truncated_error())
}

// The failure of a poll that reported an error.
fn poll_failure(native NativeWebSocket, sh Ptr[WsShared], derr WsDecError?) Error {
	if derr == null { return finish_receive(sh, native.conn, truncated_error()) }
	return handle_decode_error(native, sh, derr)
}

// Reads more bytes off the connection into the decoder.
fn fill_input(native NativeWebSocket, sh Ptr[WsShared], var decoder WsDecoder) Void! {
	got := msstd_net_connection_read(native.conn, null, null)
	body := decoder.in_message()
	if got.is_error() { return error(read_failure(native, sh, got.err(), body)) }

	chunk := got.get()

	if chunk == null {
		msg := if body {
			ws_truncated_text()
		} else {
			ws_close_error_text(WS_CLOSE_ABNORMAL, "unexpected EOF".to_bytes())
		}
		return error(finish_receive(sh, native.conn, Error(msg, kind: "EIO")))
	}

	decoder.push(chunk)
}

// Delivers a whole message; text that is not UTF-8 fails the session.
fn deliver_message(
	native NativeWebSocket, sh Ptr[WsShared], ev WsEvent
) RawWebSocketMessage! {
	if ev.text and not is_valid(ev.data) {
		ws_shared_mark_failed(sh)
		ws_send_close(native, WS_CLOSE_INVALID_PAYLOAD, Bytes([]), WS_CLOSE_WRITE_NS)
		msstd_net_connection_close(native.conn)
		return error(invalid_data())
	}

	return ok(RawWebSocketMessage(data: ev.data.clone(), text: ev.text))
}

// Answers the peer's close frame: null for a clean close, an error otherwise.
fn handle_close(
	native NativeWebSocket, sh Ptr[WsShared], in_body Bool, ev WsEvent
) RawWebSocketMessage?! {
	ws_send_close(native, ev.code, Bytes([]), WS_CONTROL_WRITE_NS)

	if not in_body and (ev.code == WS_CLOSE_NORMAL or ev.code == WS_CLOSE_GOING_AWAY) {
		ws_session_fail(sh, native.conn)
		return ok(null)
	}

	msg := if in_body {
		ws_truncated_text()
	} else {
		ws_close_error_text(ev.code, ev.data)
	}
	return error(finish_receive(sh, native.conn, Error(msg, kind: "EIO")))
}

// Answers a ping with a pong; any other event needs no answer.
fn answer_control(
	native NativeWebSocket, sh Ptr[WsShared], in_body Bool, ev WsEvent
) Void! {
	if ev.kind != EV_PING { return ok() }
	return answer_ping(native, sh, in_body, ev.data)
}

fn receive_loop(
	native NativeWebSocket, sh Ptr[WsShared], var decoder WsDecoder
) RawWebSocketMessage?! {
	while true {
		polled := decoder.poll()

		if polled.status == POLL_WAIT {
			fill_input(native, sh, decoder)?
			continue
		}

		if polled.status == POLL_ERROR {
			return error(poll_failure(native, sh, polled.err))
		}

		ev := polled.event
		if ev == null { continue }
		if ev.kind == EV_MESSAGE { return ok(deliver_message(native, sh, ev)?) }
		if ev.kind == EV_CLOSE {
			return handle_close(native, sh, decoder.in_message(), ev)
		}

		answer_control(native, sh, decoder.in_message(), ev)?
	}
}

export fn ws_session_receive(
	native NativeWebSocket, var decoder WsDecoder
) RawWebSocketMessage?! {
	sh := native.shared
	if sh == null or ws_session_ended(sh, native.conn) {
		return error(resource_closed())
	}

	ws_shared_begin_read(sh)?

	_rguard := ReadGuard(shared: sh, active: true)
	return receive_loop(native, sh, decoder)
}
