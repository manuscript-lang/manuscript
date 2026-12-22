// conform: tags=testing,tier-io
// conform: phase=test
// ms: allow_effect std.net.connect
import (
	Bytes, BytesBuilder from "@std/bytes.ms",
	promise from "@std/concurrency/promise.ms",
	base64_encode from "@std/data/encoding.ms",
	pipe from "@std/io/io.ms",
	read_all from "@std/io/streams.ms",
	HttpClientOptions, HttpExchange, HttpMethod, HttpRequest, HttpServerOptions,
	RequestOptions, buffered, headers, reply, text from "@std/net/http.ms",
	Connection, accept_tls, connect, http_client, listen, listen_tls, serve, start_tls,
	web_socket from "@std/net/net.ms",
	TlsOptions from "@std/net/tls.ms",
	WebSocketOptions from "@std/net/websocket.ms",
	expect_equal, expect_error, expect_ok, expect_true from "@std/test/test.ms",

	certificate, private_key from "./support/certificates.ms",
	recv, send from "./support/conn.ms",
)

fn write_bytes(var conn &Connection, data &Bytes) Void! {
	conn.output.write(data.clone())?
	return conn.output.flush()
}

fn u32(v Int) Int {
	return v & 4294967295
}

fn rol32(v, n Int) Int {
	x := u32(v)
	return u32((x << n) | (x >>> (32 - n)))
}

fn append_u32_be(var out &BytesBuilder, v Int) Void {
	x := u32(v)
	out.append((x >>> 24).to_uint8() or 0)
	out.append(((x >>> 16) & 255).to_uint8() or 0)
	out.append(((x >>> 8) & 255).to_uint8() or 0)
	out.append((x & 255).to_uint8() or 0)
}

fn sha1_round_f(i, b, c, d Int) Int {
	if i < 20 { return (b & c) | (u32(~b) & d) }
	if i < 40 { return b ^ c ^ d }
	if i < 60 { return (b & c) | (b & d) | (c & d) }

	return b ^ c ^ d
}

fn sha1_round_k(i Int) Int {
	if i < 20 { return 1518500249 }
	if i < 40 { return 1859775393 }
	if i < 60 { return 2400959708 }

	return 3395469782
}

fn sha1_words(data &Bytes, off UInt) List[Int] {
	var w = [0].repeated(80)
	n16 UInt := 16

	for i in 0..n16 {
		b := off + i * 4
		w[i] = (
			data.get(b).to_int() * 16777216 + data.get(b + 1).to_int() * 65536
			+ data.get(b + 2).to_int() * 256 + data.get(b + 3).to_int()
		)
	}

	n80 UInt := 80
	for i in 16..n80 {
		w[i] = rol32(w[i - 3] ^ w[i - 8] ^ w[i - 14] ^ w[i - 16], 1)
	}
	return w
}

fn sha1_bytes(msg &Bytes) Bytes {
	var padded = BytesBuilder()
	padded.append_bytes(msg)
	padded.append(128)
	while (padded.length() + 8) % 64 != 0 {
		padded.append(0)
	}

	bit_len := (msg.length() * 8).to_int() or 0
	append_u32_be(padded, bit_len >>> 32)
	append_u32_be(padded, u32(bit_len))

	data := padded.build()
	var h0 = 1732584193
	var h1 = 4023233417
	var h2 = 2562383102
	var h3 = 271733878
	var h4 = 3285377520
	var off UInt = 0

	while off < data.length() {
		w := sha1_words(data, off)
		var a = h0
		var b = h1
		var c = h2
		var d = h3
		var e = h4
		n80 UInt := 80

		for i in 0..n80 {
			ii := i.to_int() or 0
			temp := u32(
				rol32(a, 5) + sha1_round_f(
					ii, b, c, d
				) + e + sha1_round_k(ii) + w[i]
			)
			e = d
			d = c
			c = rol32(b, 30)
			b = a
			a = temp
		}

		h0 = u32(h0 + a)
		h1 = u32(h1 + b)
		h2 = u32(h2 + c)
		h3 = u32(h3 + d)
		h4 = u32(h4 + e)
		off += 64
	}

	var out = BytesBuilder()
	append_u32_be(out, h0)
	append_u32_be(out, h1)
	append_u32_be(out, h2)
	append_u32_be(out, h3)
	append_u32_be(out, h4)
	return out.build()
}

fn ws_accept_value(key &String) String {
	magic := f"{key}258EAFA5-E914-47DA-95CA-C5AB0DC85B11"
	return base64_encode(sha1_bytes(magic.to_bytes()))
}

fn read_http_head(var conn &Connection) String! {
	var text_out = ""

	while not text_out.contains("\r\n\r\n") {
		chunk := recv(conn, 2.seconds())?
		if chunk == null { break }

		text_out += chunk.decode_utf8() or ""
	}

	return ok(text_out)
}

fn extract_ws_key(head &String) String {
	for line in head.split("\r\n") {
		if line.lower().starts_with("sec-websocket-key:") {
			parts := line.split_once(":")
			if parts != null { return parts.after.trim().clone() }
		}
	}

	return ""
}

fn h2_frame(kind, flags, stream Int, payload &Bytes) Bytes {
	var out = BytesBuilder()
	n := payload.length().to_int() or 0
	out.append(((n >>> 16) & 255).to_uint8() or 0)
	out.append(((n >>> 8) & 255).to_uint8() or 0)
	out.append((n & 255).to_uint8() or 0)
	out.append((kind & 255).to_uint8() or 0)
	out.append((flags & 255).to_uint8() or 0)
	append_u32_be(out, stream & 2147483647)
	out.append_bytes(payload)
	return out.build()
}

fn h2_window_update(stream, inc Int) Bytes {
	var p = BytesBuilder()
	append_u32_be(p, inc & 2147483647)
	return h2_frame(8, 0, stream, p.build())
}

fn h2_read_exact(var conn &Connection, var buf &Bytes, need UInt) Bytes! {
	while buf.length() < need {
		chunk := recv(conn, 5.seconds())?
		if chunk == null { return error(Error("eof")) }

		var b = BytesBuilder()
		b.append_bytes(buf)
		b.append_bytes(chunk)
		buf = b.build()
	}

	out := buf.view(0, need).clone()
	buf = buf.view(need, buf.length()).clone()
	return ok(out)
}

type H2Frame {
	kind, flags, stream Int
	payload Bytes
}

fn h2_read_frame(var conn &Connection, var buf &Bytes) H2Frame! {
	hdr := h2_read_exact(conn, buf, 9)?
	n := (hdr.get(0).to_int() * 65536 + hdr.get(1).to_int() * 256 + hdr.get(2).to_int())
	kind := hdr.get(3).to_int()
	flags := hdr.get(4).to_int()
	stream := (
		(hdr.get(5).to_int() & 127) * 16777216 + hdr.get(6).to_int() * 65536
		+ hdr.get(7).to_int() * 256 + hdr.get(8).to_int()
	)
	payload := if n > 0 { h2_read_exact(conn, buf, n.to_uint64() or 0)? } else { Bytes() }
	return ok(H2Frame(kind: kind, flags: flags, stream: stream, payload: payload))
}

fn h2_hpack_literal(var b &BytesBuilder, name, val &String) Void {
	b.append(0)

	nb := name.view_bytes()
	vb := val.view_bytes()
	b.append(nb.length().to_uint8() or 0)
	b.append_bytes(nb)
	b.append(vb.length().to_uint8() or 0)
	b.append_bytes(vb)
}

test "cloned buffered HttpRequest retains its own headers after handler returns" {
	var saved = pipe[HttpRequest](4)
	var writer = saved.writer()
	var reader = saved.reader()
	server := expect_ok(serve(
		"127.0.0.1:0",
		buffered(
			request => {
				void writer.write(request.clone())
				return text(200, request.path.clone())
			}
		),
	))?
	client := expect_ok(http_client())?
	var h1 = headers()
	h1.append("X-Tag", "req-one")?

	var r1 = expect_ok(client.request(
		HttpMethod.Get, f"http://{server.address()}/first",
		options: RequestOptions(headers: h1)
	))?
	expect_equal(r1.metadata.status, 200)?
	void read_all(r1.body)

	var h2 = headers()
	h2.append("X-Tag", "req-two")?

	var r2 = expect_ok(client.request(
		HttpMethod.Get, f"http://{server.address()}/second",
		options: RequestOptions(headers: h2)
	))?
	expect_equal(r2.metadata.status, 200)?
	void read_all(r2.body)

	first := reader.next()?
	second := reader.next()?
	expect_true(first != null and second != null)?
	if first != null { expect_equal(first.headers().get("X-Tag"), "req-one")? }
	if second != null { expect_equal(second.headers().get("X-Tag"), "req-two")? }
	client.close()?
	server.close()?
	reader.close()?
}

test "start_tls and accept_tls close the socket when upgraded ends close" {
	var listener = expect_ok(listen("127.0.0.1:0"))?
	server_tls := TlsOptions(
		certificate_pem: certificate(), private_key_pem: private_key()
	)
	client_tls := TlsOptions(roots_pem: certificate(), server_name: "stdlib.test")

	accepted := promise(
		fn() Bool! {
			var plain_srv = listener.accept(2.seconds()).wait()?
			var tls_srv = accept_tls(plain_srv, server_tls, 2.seconds())?
			got := recv(tls_srv, 2.seconds())?
			eof := recv(tls_srv, 2.seconds())?
			tls_srv.close()?
			return ok(
				(
					got != null and (got.decode_utf8() or "") == "hi"
				) and eof == null
			)
		}
	)

	var plain_cli = expect_ok(connect(listener.address(), timeout: 2.seconds()).wait())?
	var tls_cli = expect_ok(start_tls(plain_cli, client_tls, 2.seconds()))?
	send(tls_cli, "hi")?

	// Close the upgraded connection while `plain_cli` is still in scope.
	tls_cli.close()?
	expect_true(accepted.wait()?)?
	plain_cli.close()?
	listener.close()?
}

test "accept_pending on a TLS listener returns EINVAL" {
	server_tls := TlsOptions(
		certificate_pem: certificate(), private_key_pem: private_key()
	)
	var listener = expect_ok(listen_tls("127.0.0.1:0", server_tls))?
	cause := expect_error(listener.accept_pending(1.seconds()).wait())?
	expect_equal(cause.kind, "EINVAL")?
	listener.close()?
}

test "websocket rejects unsolicited permessage-deflate when compression is false" {
	var listener = expect_ok(listen("127.0.0.1:0"))?

	serving := promise(
		fn() Void! {
			var conn = listener.accept(2.seconds()).wait()?
			head := read_http_head(conn)?
			key := extract_ws_key(head)
			accept := ws_accept_value(key)
			reply_text := (
				"HTTP/1.1 101 Switching Protocols\r\n"
				+ "Upgrade: websocket\r\n"
				+ "Connection: Upgrade\r\n"
				+ f"Sec-WebSocket-Accept: {accept}\r\n"
				+ "Sec-WebSocket-Extensions: permessage-deflate; server_no_context_takeover; client_no_context_takeover\r\n\r\n"
			)
			send(conn, reply_text)?
			void conn.close()
		}
	)

	url := f"ws://{listener.address()}/chat"
	cause := expect_error(
		web_socket(
			url, WebSocketOptions(compression: false, timeout: 2.seconds())
		)
	)?
	expect_true(cause.message.contains("compression"))?
	serving.wait()?
	listener.close()?
}

test "websocket server selects subprotocol from repeated Sec-WebSocket-Protocol headers" {
	server := expect_ok(serve(
		"127.0.0.1:0",
		fn(var exchange &HttpExchange) Void! {
			var ws = exchange.upgrade(subprotocols: ["second"])?
			void ws.input.next()
			void ws.close()
		}
	))?
	var conn = expect_ok(connect(server.address(), timeout: 2.seconds()).wait())?
	req := (
		"GET /ws HTTP/1.1\r\n" + f"Host: {server.address()}\r\n"
		+ "Upgrade: websocket\r\n" + "Connection: Upgrade\r\n"
		+ "Sec-WebSocket-Version: 13\r\n"
		+ "Sec-WebSocket-Key: dGhlIHNhbXBsZSBub25jZQ==\r\n"
		+ "Sec-WebSocket-Protocol: first\r\n" + "Sec-WebSocket-Protocol: second\r\n\r\n"
	)
	send(conn, req)?

	head := read_http_head(conn)?
	expect_true(head.contains("101"))?
	expect_true(head.lower().contains("sec-websocket-protocol: second"))?
	conn.close()?
	server.close()?
}

test "websocket dials IPv6 literal URLs without EINVAL" {
	bound := listen("[::1]:0")

	if bound.is_error() {
		cause := expect_error(
			web_socket(
				"ws://[::1]:1/ws", WebSocketOptions(timeout: 1.seconds())
			)
		)?
		expect_true(cause.kind != "EINVAL")?
		return
	}

	var listener = bound.get()
	addr := listener.address()
	listener.close()?

	server := expect_ok(serve(
		addr,
		fn(var exchange &HttpExchange) Void! {
			var ws = exchange.upgrade()?
			void ws.input.next()
			void ws.close()
		}
	))?
	var ws = expect_ok(web_socket(
		f"ws://{server.address()}/ws", WebSocketOptions(timeout: 2.seconds())
	))?
	ws.close()?
	server.close()?
}

test "HttpClientOptions max_idle_connections 0 disables connection reuse" {
	var listener = expect_ok(listen("127.0.0.1:0"))?

	serving := promise(
		fn() Int! {
			var count = 0

			for req_i in 0..2 {
				void req_i

				var conn = listener.accept(2.seconds()).wait()?
				void read_http_head(conn)?
				count += 1

				resp := (
					"HTTP/1.1 200 OK\r\nContent-Length: 2\r\nConnection: keep-alive\r\n\r\nok"
				)
				send(conn, resp)?

				// Wait for client to close since forbid_reuse closes after each
				// request.
				expect_true((recv(conn, 2.seconds())?) == null)?
				conn.close()?

			} return ok(count)
		}
	)

	client := expect_ok(http_client(HttpClientOptions(max_idle_connections: 0)))?
	var r1 = expect_ok(client.request(HttpMethod.Get, f"http://{listener.address()}/1"))?
	expect_equal(r1.metadata.status, 200)?
	void read_all(r1.body)

	var r2 = expect_ok(client.request(HttpMethod.Get, f"http://{listener.address()}/2"))?
	expect_equal(r2.metadata.status, 200)?
	void read_all(r2.body)
	expect_equal(serving.wait()?, 2)?
	client.close()?
	listener.close()?
}

test "HTTP/2 server preserves request headers before trailers and wakes on connection window update" {
	server_tls := TlsOptions(
		certificate_pem: certificate(), private_key_pem: private_key(), alpn: ["h2"]
	)
	client_tls := TlsOptions(
		roots_pem: certificate(), server_name: "stdlib.test", alpn: ["h2"]
	)
	server := expect_ok(serve(
		"127.0.0.1:0",
		fn(var exchange &HttpExchange) Void! {
			void exchange.body(null)?

			tag := exchange.headers().get("X-Tag") or "missing"
			return reply(exchange, text(200, f"{tag}:{"a".repeat(80000)}"))
		},
		options: HttpServerOptions(tls: server_tls)
	))?
	var conn = expect_ok(
		connect(server.address(), tls: client_tls, timeout: 2.seconds()).wait()
	)?
	var req_hdrs = BytesBuilder()
	req_hdrs.append(131)  // :method POST
	req_hdrs.append(135)  // :scheme https
	req_hdrs.append(132)  // :path /
	h2_hpack_literal(req_hdrs, ":authority", "stdlib.test")
	h2_hpack_literal(req_hdrs, "x-tag", "kept")

	var trl_hdrs = BytesBuilder()
	h2_hpack_literal(trl_hdrs, "x-trailer", "done")

	// Send preface, SETTINGS, request HEADERS, and trailer HEADERS in one write.
	var batch = BytesBuilder()
	batch.append_bytes("PRI * HTTP/2.0\r\n\r\nSM\r\n\r\n".to_bytes())
	batch.append_bytes(h2_frame(4, 0, 0, Bytes()))
	batch.append_bytes(h2_frame(1, 4, 1, req_hdrs.build()))
	batch.append_bytes(h2_frame(1, 5, 1, trl_hdrs.build()))
	write_bytes(conn, batch.build())?

	var buf = Bytes()
	var body = BytesBuilder()
	var end_stream = false
	var updated_window = false

	while not end_stream {
		frame := h2_read_frame(conn, buf)?
		if frame.kind == 4 and (frame.flags & 1) == 0 {
			write_bytes(conn, h2_frame(4, 1, 0, Bytes()))?
		}

		if frame.kind == 0 and frame.stream == 1 {
			body.append_bytes(frame.payload)
			if (frame.flags & 1) != 0 { end_stream = true }

			if not updated_window and body.length() >= 65535 {
				updated_window = true

				// Raise stream window first, then connection window (stream 0).
				write_bytes(conn, h2_window_update(1, 65535))?
				write_bytes(conn, h2_window_update(0, 65535))?
			}
		}
	}

	got := body.build().decode_utf8() or ""
	expect_equal(got.length(), 80005)?
	expect_true(got.starts_with("kept:"))?
	conn.close()?
	server.close()?
}
// expect-exit: 0
// expect-tests: passed=8 failed=0
