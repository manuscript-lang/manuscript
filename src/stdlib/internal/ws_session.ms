// ms: allow_effect ffi

// A WebSocket session: its native handle, writing queued frames, control frames,
// closing, and the send, ping and share operations the public type exposes.

import (
	Bytes from "@std/bytes.ms",
	Ptr from "@std/c.ms",
	is_valid from "@std/data/utf8.ms",
	Duration, nanoseconds from "@std/time.ms",

	invalid_data,
	invalid_input,
	limit_exceeded,
	resource_closed,
	timed_out from "@std/internal/errors.ms",
	NativeConnection,
	msstd_net_connection_alias,
	msstd_net_connection_close,
	msstd_net_connection_is_closed,
	msstd_net_connection_write_bytes from "@std/internal/net.ms",
	FlushGuard,
	STATUS_EBADF,
	STATUS_EBADMSG,
	STATUS_EINVAL,
	STATUS_EIO,
	STATUS_EOVERFLOW,
	STATUS_ETIMEDOUT,
	ShieldGuard,
	WsShared,
	alloc_queue_node,
	free_node,
	next_queued_chunk,
	remember_write_fault,
	ws_mark_close_sent,
	ws_shared_add_handle,
	ws_shared_drop_handle,
	ws_shared_enqueue,
	ws_shared_mark_closed,
	ws_shared_mark_failed,
	ws_shared_release from "@std/internal/ws_shared.ms",
	WS_CLOSE_NORMAL,
	WS_CLOSE_WRITE_NS,
	WS_CONTROL_WRITE_NS,
	WS_OP_BINARY,
	WS_OP_CLOSE,
	WS_OP_PING,
	WS_OP_TEXT,
	ws_encode_control,
	ws_encode_message,
	ws_format_close from "@std/internal/ws_wire.ms",
)

extern fn msrt_shield_enter() Void

export type NativeWebSocket {
	conn NativeConnection
	client, compress, has_limit Bool
	max_message_bytes Int
	subprotocol String
	leftover Bytes
	shared Ptr[WsShared]?
}

fn move NativeWebSocket.close() Void! {
	sh := self.shared
	self.shared = null
	if sh != null { ws_shared_release_handle(sh, self.conn) }
}

// What a handshake agreed: the role, extensions, subprotocol and size limit.
export type WsTerms {
	client, compress Bool
	subprotocol String
	max_message_bytes Int?
}

export fn open_session(
	sh Ptr[WsShared], move conn NativeConnection, terms WsTerms, move leftover Bytes
) NativeWebSocket {
	return NativeWebSocket(
		shared: sh, conn: conn, client: terms.client, compress: terms.compress,
		has_limit: terms.max_message_bytes != null,
		max_message_bytes: terms.max_message_bytes or 0,
		subprotocol: terms.subprotocol.clone(), leftover: leftover
	)
}

fn map_write_error(err Error, on_timeout String) Error {
	kind := err.kind.clone() or ""
	if kind == "EBADF" { return resource_closed() }
	if kind == "EINVAL" { return invalid_input() }

	if kind == "ETIMEDOUT" {
		if not on_timeout.is_empty() { return Error(on_timeout.clone(), kind: "EIO") }
		return timed_out()
	}

	if kind == "EIO" { return Error(err.message.clone(), kind: "EIO") }
	if kind == "EAGAIN" { return Error("operation unavailable", kind: "EIO") }
	if kind == "EBADMSG" { return Error("invalid data", kind: "EIO") }

	return Error("limit exceeded", kind: "EIO")
}

fn kind_code_of(err Error) Int {
	kind := err.kind.clone() or ""
	if kind == "EBADF" { return STATUS_EBADF }
	if kind == "EINVAL" { return STATUS_EINVAL }
	if kind == "ETIMEDOUT" { return STATUS_ETIMEDOUT }
	if kind == "EOVERFLOW" { return STATUS_EOVERFLOW }
	if kind == "EBADMSG" { return STATUS_EBADMSG }

	return STATUS_EIO
}

// Writes the queued frames in order until the queue is empty or a write fails.
fn flush_queue(
	sh Ptr[WsShared], conn NativeConnection, timeout_ns Int, on_timeout String
) Void! {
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
			remember_write_fault(sh, kind_code_of(mapped), mapped.message.clone())
			guard.active = false
			return error(mapped)
		}
	}
}

// Queues `wire` behind the frames waiting and, unless another writer is draining the
// queue, writes them. A negative `timeout_ns` waits without a limit.
export fn ws_session_write(
	sh Ptr[WsShared], conn NativeConnection, wire Bytes, timeout_ns Int,
	on_timeout String
) Void! {
	node := alloc_queue_node(wire)
	if node == null { return error(Error("out of memory", kind: "EIO")) }

	queued := ws_shared_enqueue(sh, node)

	if queued.is_error() {
		free_node(node)
		return error(queued.err().clone())
	}

	if not queued.get() { return ok() }

	return flush_queue(sh, conn, timeout_ns, on_timeout)
}

export fn ws_session_ended(sh Ptr[WsShared], conn NativeConnection) Bool {
	s := sh.read()
	return s.closed != 0 or s.failed != 0 or msstd_net_connection_is_closed(conn)
}

export fn ws_session_fail(sh Ptr[WsShared], conn NativeConnection) Void {
	ws_shared_mark_failed(sh)
	msstd_net_connection_close(conn)
}

export fn ws_close_session(sh Ptr[WsShared], conn NativeConnection) Void {
	client := ws_shared_mark_closed(sh)
	if client == null { return }

	msrt_shield_enter()

	_shield := ShieldGuard(active: true)

	if not msstd_net_connection_is_closed(conn) {
		payload := ws_format_close(WS_CLOSE_NORMAL, Bytes([]))
		frame := ws_encode_control(WS_OP_CLOSE, payload, client)

		if frame != null {
			void ws_session_write(sh, conn, frame, WS_CLOSE_WRITE_NS, "")
			ws_mark_close_sent(sh)
		}
	}

	msstd_net_connection_close(conn)
}

fn ws_shared_release_handle(sh Ptr[WsShared], conn NativeConnection) Void {
	last := ws_shared_drop_handle(sh)
	if last == null { return }

	if last { ws_close_session(sh, conn) }
	ws_shared_release(sh)
}

export fn ws_session_control(
	native NativeWebSocket, opcode Int, payload Bytes, timeout_ns Int, on_timeout String
) Void! {
	sh := native.shared
	if sh == null { return error(resource_closed()) }

	frame := ws_encode_control(opcode, payload, native.client)
	if frame == null { return error(invalid_input()) }

	ws_session_write(sh, native.conn, frame, timeout_ns, on_timeout)?
	if opcode == WS_OP_CLOSE { ws_mark_close_sent(sh) }
}

export fn ws_send_close(
	native NativeWebSocket, code Int, reason Bytes, timeout_ns Int
) Void {
	payload := ws_format_close(code, reason)
	void ws_session_control(native, WS_OP_CLOSE, payload, timeout_ns, "")
}

export fn ws_session_subprotocol(native NativeWebSocket) String {
	return native.subprotocol.clone()
}

export fn ws_session_share(native NativeWebSocket) NativeWebSocket {
	sh := native.shared
	if sh != null { ws_shared_add_handle(sh) }
	return NativeWebSocket(
		shared: sh, conn: msstd_net_connection_alias(native.conn),
		client: native.client, compress: native.compress, has_limit: native.has_limit,
		max_message_bytes: native.max_message_bytes,
		subprotocol: native.subprotocol.clone(), leftover: Bytes([])
	)
}

export fn ws_session_send(native NativeWebSocket, data Bytes, text Bool) Void! {
	sh := native.shared
	if sh == null or ws_session_ended(sh, native.conn) {
		return error(resource_closed())
	}
	if native.has_limit and data.length() > native.max_message_bytes {
		return error(limit_exceeded())
	}
	if text and not is_valid(data) {
		return error(invalid_data())
	}

	wire := ws_encode_message(
		if text { WS_OP_TEXT } else { WS_OP_BINARY }, data, native.client,
		native.compress
	)
	if wire == null {
		return error(Error("no random bytes for the masking key", kind: "EIO"))
	}

	return ws_session_write(sh, native.conn, wire, -1, "")
}

export fn ws_session_ping(native NativeWebSocket, data Bytes) Void! {
	sh := native.shared
	if sh == null or ws_session_ended(sh, native.conn) {
		return error(resource_closed())
	}

	return ws_session_control(
		native, WS_OP_PING, data, WS_CONTROL_WRITE_NS, "i/o timeout"
	)
}
