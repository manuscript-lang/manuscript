// ms: allow_effect ffi

// A native WebSocket session as the public `WebSocket`: its message streams.

import (
	ReadStream, WriteStream from "@std/io/io.ms",
	WebSocket, WebSocketKind, WebSocketMessage from "@std/net/websocket.ms",

	WsDecoder from "@std/internal/ws/codec.ms",
	NativeWebSocket,
	ws_decoder_new,
	ws_session_ping,
	ws_session_receive,
	ws_session_send,
	ws_session_share,
	ws_session_subprotocol from "@std/internal/ws/ws.ms",
)

type WebSocketSource {
	native NativeWebSocket
	decoder WsDecoder
}

// Waits for the next complete message; null once the peer closes normally. A message
// over `max_message_bytes` is `EOVERFLOW` and a text message that is not valid UTF-8 is
// `EBADMSG`; after any failure the connection is closed.
fn var WebSocketSource.next() WebSocketMessage?! {
	raw := ws_session_receive(self.native, self.decoder)?

	if raw != null {
		kind := if raw.text { WebSocketKind.Text } else { WebSocketKind.Binary }
		return ok(WebSocketMessage(raw.data, kind))
	}

	return ok(null)
}

fn move WebSocketSource.close() Void! {
	return self.native.close()
}

type WebSocketSink {
	native NativeWebSocket
}

// Sends one message. A text payload that is not valid UTF-8 returns EBADMSG, and a
// payload over `max_message_bytes` returns EOVERFLOW.
fn var WebSocketSink.write(value WebSocketMessage) Void! {
	match value.kind {
		Text => return ws_session_send(self.native, value.data, true)
		Binary => return ws_session_send(self.native, value.data, false)
		Ping => return ws_session_ping(self.native, value.data)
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
