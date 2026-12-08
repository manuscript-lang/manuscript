// conform: tags=testing,tier-io
// conform: phase=test
// ms: allow_effect std.clock.read
// ms: allow_effect std.net.connect
import (
	Bytes, BytesBuilder from "@std/bytes.ms",
	promise from "@std/concurrency/promise.ms",
	panic from "@std/core.ms",
	base64_encode from "@std/data/encoding.ms",
	CompressionFormat, decompress from "@std/io/archive.ms",
	bit_and,
	bit_not,
	bit_or,
	bit_xor,
	shift_left,
	shift_right_unsigned from "@std/math/math.ms",
	HttpExchange, HttpServerOptions from "@std/net/http.ms",
	Connection, Listener, connect, listen, serve, web_socket from "@std/net/net.ms",
	WebSocketKind, WebSocketMessage, WebSocketOptions from "@std/net/websocket.ms",
	expect_equal, expect_error, expect_true from "@std/test/test.ms",

	recv, send, within from "./support/conn.ms",
	text_headers from "./support/http.ms",
)

fn write_bytes_flush(var connection Connection, data Bytes) Void! {
	connection.output.write(data.clone())?
	return connection.output.flush()
}

fn u32(v Int) Int {
	return bit_and(v, 4294967295)
}

fn rol32(v, n Int) Int {
	x := u32(v)
	return u32(bit_or(shift_left(x, n), shift_right_unsigned(x, 32 - n)))
}

fn append_u32_be(var out BytesBuilder, v Int) Void {
	x := u32(v)
	out.append(shift_right_unsigned(x, 24).to_uint8() or 0)
	out.append(bit_and(shift_right_unsigned(x, 16), 255).to_uint8() or 0)
	out.append(bit_and(shift_right_unsigned(x, 8), 255).to_uint8() or 0)
	out.append(bit_and(x, 255).to_uint8() or 0)
}

fn sha1_bytes(msg Bytes) Bytes {
	var padded = BytesBuilder()
	padded.append_bytes(msg)
	padded.append(128)
	while (padded.length() + 8) % 64 != 0 {
		padded.append(0)
	}

	bit_len := msg.length() * 8
	append_u32_be(padded, shift_right_unsigned(bit_len, 32))
	append_u32_be(padded, u32(bit_len))

	data := padded.build()
	var h0 = 1732584193
	var h1 = 4023233417
	var h2 = 2562383102
	var h3 = 271733878
	var h4 = 3285377520
	var off = 0

	while off < data.length() {
		var w = [0].repeated(80)

		for i in 0..16 {
			b := off + i * 4
			w[i] = (
				data.get(b).to_int() * 16777216
				+ data.get(b + 1).to_int() * 65536
				+ data.get(b + 2).to_int() * 256
				+ data.get(b + 3).to_int()
			)
		}

		for i in 16..80 {
			w[i] = rol32(
				bit_xor(
					bit_xor(w[i - 3], w[i - 8]),
					bit_xor(w[i - 14], w[i - 16]),
				),
				1,
			)
		}

		var a = h0
		var b = h1
		var c = h2
		var d = h3
		var e = h4

		for i in 0..80 {
			var f = 0
			var k = 0

			if i < 20 {
				f = bit_or(bit_and(b, c), bit_and(u32(bit_not(b)), d))
				k = 1518500249
			} else if i < 40 {
				f = bit_xor(bit_xor(b, c), d)
				k = 1859775393
			} else if i < 60 {
				f = bit_or(bit_or(bit_and(b, c), bit_and(b, d)), bit_and(c, d))
				k = 2400959708
			} else {
				f = bit_xor(bit_xor(b, c), d)
				k = 3395469782
			}

			temp := u32(rol32(a, 5) + f + e + k + w[i])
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

fn accept_for_key(key String) String {
	joined := (key + "258EAFA5-E914-47DA-95CA-C5AB0DC85B11").to_bytes()
	return base64_encode(sha1_bytes(joined))
}

type RawFrame {
	fin, rsv1, masked Bool
	opcode Int
	payload Bytes
}

type AcceptedRaw {
	conn Connection
	head String
	buf BytesBuilder
}

fn append_server_frame(
	var out BytesBuilder,
	opcode Int,
	fin,
	rsv1 Bool,
	payload Bytes,
) Void {
	b0 := opcode % 16 + (if fin { 128 } else { 0 }) + (if rsv1 { 64 } else { 0 })
	out.append(b0.to_uint8() or 0)

	plen := payload.length()

	if plen < 126 {
		out.append(plen.to_uint8() or 0)
	} else {
		out.append(126)
		out.append((plen / 256 % 256).to_uint8() or 0)
		out.append((plen % 256).to_uint8() or 0)
	}

	out.append_bytes(payload)
}

fn server_frame_bytes(opcode Int, fin, rsv1 Bool, payload Bytes) Bytes {
	var out = BytesBuilder()
	append_server_frame(out, opcode, fin, rsv1, payload)
	return out.build()
}

fn read_until_head(var conn Connection, var buf BytesBuilder) String! {
	while true {
		s := buf.view(0, buf.length()).clone()
		idx := find_head_end(s)

		if idx >= 0 {
			head := s.view(0, idx).clone().decode_utf8() or ""
			void buf.drain()
			if s.length() > idx {
				buf.append_bytes(s.view(idx, s.length()))
			}
			return ok(head)
		}

		chunk := recv(conn, 2.seconds())?
		if chunk == null { return error(Error("eof", kind: "EIO")) }

		buf.append_bytes(chunk)
	}
}

fn find_head_end(b Bytes) Int {
	var i = 0

	while i + 3 < b.length() {
		if (
			b.get(i).to_int() == 13
			and b.get(i + 1).to_int() == 10
			and b.get(i + 2).to_int() == 13
			and b.get(i + 3).to_int() == 10
		) {
			return i + 4
		}

		i += 1
	}

	return -1
}

fn read_at_least(var conn Connection, var buf BytesBuilder, need Int) Bytes! {
	while buf.length() < need {
		chunk := recv(conn, 2.seconds())?
		if chunk == null { return error(Error("eof", kind: "EIO")) }

		buf.append_bytes(chunk)
	}

	all := buf.drain()
	head := all.view(0, need).clone()
	if all.length() > need {
		buf.append_bytes(all.view(need, all.length()))
	}
	return ok(head)
}

fn read_client_frame(var conn Connection, var buf BytesBuilder) RawFrame! {
	h := read_at_least(conn, buf, 2)?
	b0 := h.get(0).to_int()
	b1 := h.get(1).to_int()
	fin := (b0 / 128) % 2 == 1
	rsv1 := (b0 / 64) % 2 == 1
	opcode := b0 % 16
	masked := (b1 / 128) % 2 == 1
	var plen = b1 % 128

	if plen == 126 {
		ext := read_at_least(conn, buf, 2)?
		plen = ext.get(0).to_int() * 256 + ext.get(1).to_int()
	}

	var key = Bytes([])
	if masked { key = read_at_least(conn, buf, 4)? }

	raw := read_at_least(conn, buf, plen)?
	if not masked {
		return ok(
			RawFrame(
				fin: fin,
				rsv1: rsv1,
				masked: false,
				opcode: opcode,
				payload: raw,
			)
		)
	}

	var dec = BytesBuilder()
	for i in 0..plen {
		dec.append(
			bit_xor(
				raw.get(i).to_int(),
				key.get(i % 4).to_int(),
			).to_uint8() or 0
		)
	}
	return ok(
		RawFrame(
			fin: fin,
			rsv1: rsv1,
			masked: true,
			opcode: opcode,
			payload: dec.build(),
		)
	)
}

fn header_value(head, target String) String {
	lines := head.split("\r\n")

	for line in lines {
		colon := line.index_of(":")

		if colon != null {
			name := line.slice(0, colon)
			if name.lower() == target.lower() {
				return line.slice(colon + 1, line.length()).trim().clone()
			}
		}
	}

	return ""
}

fn raw_ws_accept(listener Listener, extra_resp String) AcceptedRaw! {
	var conn = listener.accept(2.seconds()).wait()?
	var buf = BytesBuilder()
	head := read_until_head(conn, buf)?
	key := header_value(head, "Sec-WebSocket-Key")
	accept := accept_for_key(key)
	resp := (
		f"HTTP/1.1 101 Switching Protocols\r\nUpgrade: websocket\r\nConnection: Upgrade\r\n"
		+ f"Sec-WebSocket-Accept: {accept}\r\n{extra_resp}\r\n"
	)
	send(conn, resp)?
	return ok(AcceptedRaw(conn: conn, head: head, buf: buf))
}

fn reject_exchange_handler(var exchange HttpExchange) Void! {
	if exchange.path() == "/any" {
		void exchange.upgrade(allowed_origins: ["https://allowed.test"])?
		return ok()
	}

	if exchange.path() == "/same" {
		void exchange.upgrade(allowed_origins: [])?
		return ok()
	}

	void exchange.upgrade(allowed_origins: [], subprotocols: ["chat", "json"])?
}

fn send_raw_upgrade(address, method, extra String) String! {
	var client = connect(address, timeout: 2.seconds()).wait()?
	req := (
		f"{method} /sub HTTP/1.1\r\nHost: 127.0.0.1\r\nUpgrade: websocket\r\n"
		+ f"Connection: Upgrade\r\nSec-WebSocket-Key: dGhlIHNhbXBsZSBub25jZQ==\r\n{extra}\r\n"
	)
	send(client, req)?

	reply := ((recv(client, 2.seconds())?) or Bytes([])).decode_utf8() or ""
	return ok(reply)
}

test "rejected upgrades return RFC 6455 HTTP statuses, version 13, and Date header" {
	server := serve(
		address: "127.0.0.1:0",
		handler: reject_exchange_handler,
		options: HttpServerOptions(
			timeout: 3.seconds(),
			grace: 0.seconds(),
			tls: null,
		),
	)?
	addr := server.address()
	r405 := send_raw_upgrade(addr, "POST", "Sec-WebSocket-Version: 13\r\n")?
	expect_true(r405.starts_with("HTTP/1.1 405 Method Not Allowed\r\n"))?
	expect_true(r405.contains("Sec-Websocket-Version: 13\r\n"))?
	expect_true(r405.contains("Date: "))?

	r426 := send_raw_upgrade(addr, "GET", "Sec-WebSocket-Version: 8\r\n")?
	expect_true(r426.starts_with("HTTP/1.1 426 Upgrade Required\r\n"))?
	expect_true(r426.contains("Sec-Websocket-Version: 13\r\n"))?

	r400 := send_raw_upgrade(addr, "GET", "")?
	expect_true(r400.starts_with("HTTP/1.1 400 Bad Request\r\n"))?
	expect_true(r400.contains("Sec-Websocket-Version: 13\r\n"))?

	var c403 = connect(addr, timeout: 2.seconds()).wait()?
	send(
		c403,
		"GET /any HTTP/1.1\r\nHost: 127.0.0.1\r\nOrigin: https://evil.test\r\nUpgrade: websocket\r\nConnection: Upgrade\r\nSec-WebSocket-Version: 13\r\nSec-WebSocket-Key: dGhlIHNhbXBsZSBub25jZQ==\r\n\r\n",
	)?

	r403 := ((recv(c403, 2.seconds())?) or Bytes([])).decode_utf8() or ""
	expect_true(r403.starts_with("HTTP/1.1 403 Forbidden\r\n"))?

	var csame_bad = connect(addr, timeout: 2.seconds()).wait()?
	send(
		csame_bad,
		f"GET /same HTTP/1.1\r\nHost: {addr}\r\nOrigin: http://other.test\r\nUpgrade: websocket\r\nConnection: Upgrade\r\nSec-WebSocket-Version: 13\r\nSec-WebSocket-Key: dGhlIHNhbXBsZSBub25jZQ==\r\n\r\n",
	)?

	rsame_bad := ((recv(csame_bad, 2.seconds())?) or Bytes([])).decode_utf8() or ""
	expect_true(rsame_bad.starts_with("HTTP/1.1 403 Forbidden\r\n"))?

	var csame_ok = connect(addr, timeout: 2.seconds()).wait()?
	send(
		csame_ok,
		f"GET /same HTTP/1.1\r\nHost: {addr}\r\nOrigin: http://{addr}\r\nUpgrade: websocket\r\nConnection: Upgrade\r\nSec-WebSocket-Version: 13\r\nSec-WebSocket-Key: dGhlIHNhbXBsZSBub25jZQ==\r\n\r\n",
	)?

	var bsame_ok = BytesBuilder()
	rsame_ok := read_until_head(csame_ok, bsame_ok)?
	expect_true(rsame_ok.starts_with("HTTP/1.1 101 Switching Protocols\r\n"))?

	var callow_case = connect(addr, timeout: 2.seconds()).wait()?
	send(
		callow_case,
		"GET /any HTTP/1.1\r\nHost: 127.0.0.1\r\nOrigin: HTTPS://ALLOWED.TEST\r\nUpgrade: websocket\r\nConnection: Upgrade\r\nSec-WebSocket-Version: 13\r\nSec-WebSocket-Key: dGhlIHNhbXBsZSBub25jZQ==\r\n\r\n",
	)?

	rallow_case := ((recv(callow_case, 2.seconds())?) or Bytes([])).decode_utf8() or ""
	expect_true(rallow_case.starts_with("HTTP/1.1 403 Forbidden\r\n"))?

	var callow_ok = connect(addr, timeout: 2.seconds()).wait()?
	send(
		callow_ok,
		"GET /any HTTP/1.1\r\nHost: 127.0.0.1\r\nOrigin: https://allowed.test\r\nUpgrade: websocket\r\nConnection: Upgrade\r\nSec-WebSocket-Version: 13\r\nSec-WebSocket-Key: dGhlIHNhbXBsZSBub25jZQ==\r\n\r\n",
	)?

	var ballow_ok = BytesBuilder()
	rallow_ok := read_until_head(callow_ok, ballow_ok)?
	expect_true(rallow_ok.starts_with("HTTP/1.1 101 Switching Protocols\r\n"))?
}

test "client rejects forbidden handshake headers and unoffered subprotocols" {
	server := serve(
		address: "127.0.0.1:0",
		handler: reject_exchange_handler,
		options: HttpServerOptions(
			timeout: 3.seconds(),
			grace: 0.seconds(),
			tls: null,
		),
	)?
	url := f"ws://{server.address()}/sub"

	for bad_name in [
		"Upgrade", "Connection", "Host", "Sec-WebSocket-Key", "Sec-WebSocket-Version",
		"Sec-WebSocket-Protocol", "Sec-WebSocket-Extensions"
	] {
		hdrs := text_headers({bad_name: "v"})?
		res := web_socket(url, WebSocketOptions(headers: hdrs, timeout: 2.seconds()))
		e := expect_error(res)?
		expect_equal(e.kind, "EINVAL")?
	}

	listener := listen("127.0.0.1:0")?

	srv := promise(
		() => {
			var acc = raw_ws_accept(listener, "Sec-WebSocket-Protocol: rogue\r\n")?
			void acc.head.length()
			return ok(0)
		}
	)

	bad_proto := web_socket(
		f"ws://{listener.address()}/",
		WebSocketOptions(subprotocols: ["echo"], timeout: 2.seconds()),
	)
	eb := expect_error(bad_proto)?
	expect_equal(eb.kind, "EIO")?
	void srv.wait()?
}

test "fragmented text/binary frames and ping/auto-pong roundtrip" {
	listener := listen("127.0.0.1:0")?

	srv := promise(
		() => {
			var acc = raw_ws_accept(listener, "")?
			var chunk = BytesBuilder()
			append_server_frame(chunk, 1, false, false, "hé".to_bytes())
			append_server_frame(chunk, 9, true, false, "srv-ping".to_bytes())
			append_server_frame(chunk, 0, true, false, "llo".to_bytes())
			append_server_frame(chunk, 2, false, false, Bytes([1, 2]))
			append_server_frame(chunk, 0, true, false, Bytes([3, 4]))
			write_bytes_flush(acc.conn, chunk.build())?

			pong := read_client_frame(acc.conn, acc.buf)?
			expect_equal(pong.opcode, 10)?
			expect_true(pong.masked)?
			expect_equal(pong.payload, "srv-ping".to_bytes())?

			ping := read_client_frame(acc.conn, acc.buf)?
			expect_equal(ping.opcode, 9)?
			expect_equal(ping.payload, "cli-ping".to_bytes())?
			write_bytes_flush(
				acc.conn,
				server_frame_bytes(10, true, false, ping.payload),
			)?
			write_bytes_flush(
				acc.conn,
				server_frame_bytes(8, true, false, Bytes([3, 232])),
			)?
			return ok(0)
		}
	)

	var ws = web_socket(
		f"ws://{listener.address()}/",
		WebSocketOptions(timeout: 2.seconds()),
	)?
	m1 := (within(ws.input, 2.seconds())?) or panic("expected text")
	expect_equal(m1.kind, WebSocketKind.Text)?
	expect_equal(m1.data, "héllo".to_bytes())?

	m2 := (within(ws.input, 2.seconds())?) or panic("expected binary")
	expect_equal(m2.kind, WebSocketKind.Binary)?
	expect_equal(m2.data, Bytes([1, 2, 3, 4]))?
	ws.output.write(WebSocketMessage("cli-ping".to_bytes(), WebSocketKind.Ping))?

	eof := within(ws.input, 2.seconds())?
	expect_true(eof == null)?
	void srv.wait()?
}

test "invalid UTF-8 returns EBADMSG, oversize returns EOVERFLOW, and close codes map cleanly" {
	// 1. Invalid UTF-8 text payload
	l1 := listen("127.0.0.1:0")?

	s1 := promise(
		() => {
			var acc = raw_ws_accept(l1, "")?
			write_bytes_flush(
				acc.conn,
				server_frame_bytes(1, true, false, Bytes([255, 254])),
			)?

			close_reply := read_client_frame(acc.conn, acc.buf)?
			expect_equal(close_reply.opcode, 8)?
			expect_equal(
				close_reply.payload.get(
					0
				).to_int() * 256 + close_reply.payload.get(1).to_int(),
				1007,
			)?
			return ok(0)
		}
	)

	var ws1 = web_socket(
		f"ws://{l1.address()}/",
		WebSocketOptions(timeout: 2.seconds()),
	)?
	r1 := within(ws1.input, 2.seconds())
	e1 := expect_error(r1)?
	expect_equal(e1.kind, "EBADMSG")?
	void s1.wait()?

	// 2. Oversize message
	l2 := listen("127.0.0.1:0")?

	s2 := promise(
		() => {
			var acc = raw_ws_accept(l2, "")?
			write_bytes_flush(
				acc.conn,
				server_frame_bytes(2, true, false, "123456".to_bytes()),
			)?
			return ok(0)
		}
	)

	var ws2 = web_socket(
		f"ws://{l2.address()}/",
		WebSocketOptions(max_message_bytes: 5, timeout: 2.seconds()),
	)?
	r2 := within(ws2.input, 2.seconds())
	e2 := expect_error(r2)?
	expect_equal(e2.kind, "EOVERFLOW")?
	void s2.wait()?

	// 3. Non-normal close code 1008 -> EIO
	l3 := listen("127.0.0.1:0")?

	s3 := promise(
		() => {
			var acc = raw_ws_accept(l3, "")?
			write_bytes_flush(
				acc.conn,
				server_frame_bytes(
					8,
					true,
					false,
					Bytes([3, 240, 110, 111]),
				),
			)?
			return ok(0)
		}
	)

	var ws3 = web_socket(
		f"ws://{l3.address()}/",
		WebSocketOptions(timeout: 2.seconds()),
	)?
	r3 := within(ws3.input, 2.seconds())
	e3 := expect_error(r3)?
	expect_equal(e3.kind, "EIO")?
	expect_true(e3.message.contains("1008"))?
	void s3.wait()?

	// 4. Abrupt EOF -> EIO
	l4 := listen("127.0.0.1:0")?

	s4 := promise(
		() => {
			var acc = raw_ws_accept(l4, "")?
			void acc.head.length()
			return ok(0)
		}
	)

	var ws4 = web_socket(
		f"ws://{l4.address()}/",
		WebSocketOptions(timeout: 2.seconds()),
	)?
	r4 := within(ws4.input, 2.seconds())
	e4 := expect_error(r4)?
	expect_equal(e4.kind, "EIO")?
	void s4.wait()?
}

test "permessage-deflate roundtrips compressed messages with RSV1 over TCP" {
	listener := listen("127.0.0.1:0")?

	srv := promise(
		() => {
			var acc = raw_ws_accept(
				listener,
				"Sec-WebSocket-Extensions: permessage-deflate; server_no_context_takeover; client_no_context_takeover\r\n",
			)?
			expect_true(
				header_value(
					acc.head,
					"Sec-WebSocket-Extensions",
				).contains("permessage-deflate")
			)?

			f := read_client_frame(acc.conn, acc.buf)?
			expect_equal(f.opcode, 1)?
			expect_true(f.rsv1)?

			var inf_in = BytesBuilder()
			inf_in.append_bytes(f.payload)
			inf_in.append_bytes(Bytes([0, 0, 255, 255, 1, 0, 0, 255, 255]))

			plain := decompress(inf_in.build(), CompressionFormat.Deflate, null)?
			expect_equal(plain, "hello permessage-deflate".repeat(8).to_bytes())?

			reply_text := "compressed reply!".to_bytes()
			n := reply_text.length()
			var blk = BytesBuilder()
			blk.append(0)
			blk.append((n % 256).to_uint8() or 0)
			blk.append((n / 256).to_uint8() or 0)

			inv := 65535 - n
			blk.append((inv % 256).to_uint8() or 0)
			blk.append((inv / 256).to_uint8() or 0)
			blk.append_bytes(reply_text)
			blk.append(0)
			write_bytes_flush(acc.conn, server_frame_bytes(1, true, true, blk.build()))?
			write_bytes_flush(
				acc.conn,
				server_frame_bytes(8, true, false, Bytes([3, 232])),
			)?
			return ok(0)
		}
	)

	var ws = web_socket(
		f"ws://{listener.address()}/",
		WebSocketOptions(compression: true, timeout: 2.seconds()),
	)?
	ws.output.write(
		WebSocketMessage(
			"hello permessage-deflate".repeat(8).to_bytes(),
			WebSocketKind.Text,
		)
	)?

	got := (within(ws.input, 2.seconds())?) or panic("expected compressed reply")
	expect_equal(got.kind, WebSocketKind.Text)?
	expect_equal(got.data, "compressed reply!".to_bytes())?

	eof := within(ws.input, 2.seconds())?
	expect_true(eof == null)?
	void srv.wait()?
}
// expect-exit: 0
// expect-tests: passed=5 failed=0
