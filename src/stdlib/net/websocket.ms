import (
	Bytes from "@std/bytes.ms",
	ReadStream, WriteStream from "@std/io/io.ms",
	HttpHeaders, headers from "@std/net/http.ms",
	TlsOptions from "@std/net/tls.ms",
	Duration from "@std/time.ms",

	NativeWebSocket,
	msstd_websocket_close_if_last,
	msstd_websocket_ping_bytes,
	msstd_websocket_receive,
	msstd_websocket_send_bytes,
	msstd_websocket_share,
	msstd_websocket_subprotocol from "@std/internal/net.ms",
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
}

// Waits for the next complete message; null once the peer closes normally. A message
// over `max_message_bytes` is `EOVERFLOW` and a text message that is not valid UTF-8 is
// `EBADMSG`; after any failure the connection is closed.
fn var WebSocketSource.next() WebSocketMessage?! {
	raw := msstd_websocket_receive(self.native)?

	if raw != null {
		kind := if raw.text { WebSocketKind.Text } else { WebSocketKind.Binary }
		return ok(WebSocketMessage(raw.data, kind))
	}

	return ok(null)
}

fn move WebSocketSource.close() Void! {
	msstd_websocket_close_if_last(self.native)
}

type WebSocketSink {
	native NativeWebSocket
}

// Sends one message. A text payload that is not valid UTF-8 returns EBADMSG, and a
// payload over `max_message_bytes` returns EOVERFLOW.
fn var WebSocketSink.write(move value WebSocketMessage) Void! {
	match value.kind {
		Text => return msstd_websocket_send_bytes(self.native, value.data, true)
		Binary => return msstd_websocket_send_bytes(self.native, value.data, false)
		Ping => return msstd_websocket_ping_bytes(self.native, value.data)
	}
}

fn var WebSocketSink.flush() Void! {
	return ok()
}

fn move WebSocketSink.close() Void! {
	msstd_websocket_close_if_last(self.native)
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
export fn web_socket_from(move native NativeWebSocket) WebSocket {
	subprotocol := msstd_websocket_subprotocol(native)
	other := msstd_websocket_share(native)
	return WebSocket(
		input: ReadStream[WebSocketMessage](WebSocketSource(native)),
		output: WriteStream[WebSocketMessage](WebSocketSink(other)),
		subprotocol: subprotocol,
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
	max_message_bytes Int? = null
	// Time budget for connecting and completing the opening handshake. null waits
	// indefinitely and a negative duration is rejected.
	timeout Duration? = null
	// TLS settings for `wss` URLs: trusted roots, client identity, and protocols.
	tls TlsOptions = TlsOptions()
	// When True, offers per-message compression during the handshake; it applies only
	// if the peer agrees.
	compression Bool = false
}

// The part of `WebSocketOptions` the native handshake reads, in the native layout
// (`MsWebSocketOptionsWire` in `src/runtime/std/ws_dial.h`).
export type WebSocketWire {
	// The `tls.server_name` of the options.
	tls_server_name String
	// The `tls.roots_pem` of the options.
	tls_roots_pem String
	// The `tls.certificate_pem` of the options.
	tls_certificate_pem String
	// The `tls.private_key_pem` of the options.
	tls_private_key_pem String
	// The `tls.alpn` of the options.
	tls_alpn List[String]
	// The `tls.require_client_certificate` of the options.
	tls_require_client_certificate Bool
	// The `compression` of the options.
	compression Bool
	// True when the caller sets an explicit incoming-message byte limit; false leaves
	// the default 16 MiB cap in effect.
	max_message_bytes_present Bool
	// Maximum incoming message size in bytes when `max_message_bytes_present` is true;
	// ignored otherwise.
	max_message_bytes Int
	// True when the caller sets an explicit handshake timeout; false waits without a
	// deadline.
	timeout_present Bool
	// Handshake timeout in nanoseconds when `timeout_present` is true; ignored
	// otherwise.
	timeout Int
}
