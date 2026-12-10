// ms: allow_effect ffi

import (
	Bytes from "@std/bytes.ms",
	ReadStream, WriteStream from "@std/io/io.ms",
	HttpHeaders, headers from "@std/net/http.ms",
	TlsOptions from "@std/net/tls.ms",
	Duration from "@std/time.ms",

	WsDecoder from "@std/internal/ws/codec.ms",
	NativeWebSocket,
	ws_decoder_new,
	ws_session_ping,
	ws_session_receive,
	ws_session_send,
	ws_session_share,
	ws_session_subprotocol from "@std/internal/ws/ws.ms",
)

// The kind of a WebSocket message.
export enum WebSocketKind {
	Text  // A text frame: the payload is valid UTF-8.
	Binary  // A binary frame: the payload is arbitrary bytes.
	Ping  // A ping control frame, at most 125 bytes. It is only written; the connection answers the peer's pings with pongs itself.
}

// One WebSocket message.
export type WebSocketMessage {
	// The payload bytes; for a text message they are the UTF-8 encoding of the text.
	data Bytes
	// Whether the message is text, binary, or a ping.
	kind WebSocketKind
}

// A message as the native layer reports it.
export type RawWebSocketMessage {
	// The payload bytes; for a text frame they are the UTF-8 encoding of the text.
	data Bytes
	// True for a text frame, false for a binary frame.
	text Bool
}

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

/*
A WebSocket connection: `input` reads whole messages and `output` writes them. Move the streams to different tasks to
receive and send at once. The connection closes, after a normal-closure frame, when both streams are closed. Closing the
`WebSocket` closes both.
*/
export type WebSocket {
	// Messages from the peer; null once the peer closes normally.
	input ReadStream[WebSocketMessage]
	// Messages to the peer.
	output WriteStream[WebSocketMessage]
	// The subprotocol the server selected during the handshake, or an empty string when
	// none was negotiated.
	subprotocol String
}

// Closes both streams, and with them the connection.
fn move WebSocket.close() Void! {
	self.input.close()?
	return self.output.close()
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

// Settings for opening a WebSocket client connection: headers, subprotocols, message
// size limit, time budget, TLS settings, and compression.
export type WebSocketOptions {
	// Extra handshake headers. `Upgrade`, `Connection`, `Host` and `Sec-WebSocket-*`
	// cannot be set.
	headers HttpHeaders = headers()
	// Subprotocols to offer, in preference order.
	subprotocols List[String] = []
	// Largest message accepted or sent, in bytes. Must be positive; null sets no limit.
	max_message_bytes UInt? = null
	// Time budget for connecting and completing the opening handshake. null waits
	// indefinitely and a negative duration is rejected.
	timeout Duration? = null
	// TLS settings for `wss` URLs: trusted roots, client identity, and protocols.
	tls TlsOptions = TlsOptions()
	// When True, offers per-message compression during the handshake; it applies only
	// if the peer agrees.
	compression Bool = false
}
