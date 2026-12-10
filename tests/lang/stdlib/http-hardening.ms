// conform: tags=testing,tier-io
// conform: phase=test
import (
	Bytes, join from "@std/bytes.ms",
	Placement,
	Promise,
	PromiseOptions,
	promise,
	wait_all from "@std/concurrency/promise.ms",
	HttpExchange,
	HttpRequest,
	HttpResponse,
	HttpServerOptions,
	buffered,
	headers,
	reply,
	text from "@std/net/http.ms",
	Connection, connect, http_client, serve from "@std/net/net.ms",
	read_file, temporary, write_file from "@std/os/fs.ms",
	expect_ok from "@std/test/test.ms",
	sleep from "@std/time.ms",

	recv, send, send_bytes from "./support/conn.ms",
)

fn ok_route(request &HttpRequest) HttpResponse {
	return HttpResponse(status: 200, headers: headers(), body: "ok".to_bytes())
}

fn slow_route(request &HttpRequest) HttpResponse {
	void sleep(30.seconds()).wait()
	return HttpResponse(status: 200, headers: headers(), body: "late".to_bytes())
}

test "serve ends a connection that trickles its request head" {
	server := (
		expect_ok(serve(
			address: "127.0.0.1:0", handler: buffered(ok_route),
			options: HttpServerOptions(timeout: 400.milliseconds())
		))?
	)
	var client = expect_ok(connect(server.address(), timeout: 2.seconds()).wait())?
	expect_ok(send(client, "GET / HTTP/1.1\r\nHost: t\r\nX-Slow: "))?

	// One byte every 100 ms never completes the head; the budget still runs out.
	var sent = 0

	while sent < 30 {
		void sleep(100.milliseconds()).wait()

		written := send(client, "a")
		if written.is_error() { break }

		sent += 1
	}

	// The server closes the connection, so a write fails before the trickle ends. The
	// read may then see an error (a reset on macOS) instead of an end of stream.
	if sent == 30 { return error(Error("trickled request head was never cut off")) }

	if reply := recv(client, 3.seconds()) {
		text := (reply or Bytes([])).decode_utf8() or ""
		if text.starts_with("HTTP/1.1 200") {
			return error(Error(f"incomplete request was served: {text}"))
		}
	}
}

test "close cancels a handler that outlives the grace period" {
	var server = (
		expect_ok(serve(
			address: "127.0.0.1:0", handler: buffered(slow_route),
			options: HttpServerOptions(grace: 200.milliseconds())
		))?
	)
	var client = expect_ok(connect(server.address(), timeout: 2.seconds()).wait())?
	expect_ok(send(client, "GET / HTTP/1.1\r\nHost: t\r\n\r\n"))?
	void sleep(100.milliseconds()).wait()
	server.close()?

	// An error here is the connection ending (a reset on macOS); only a served reply
	// fails.
	if reply := recv(client, 5.seconds()) {
		text := (reply or Bytes([])).decode_utf8() or ""
		if text.starts_with("HTTP/1.1 200") {
			return error(Error("handler finished instead of being cancelled"))
		}
	}
}

test "close cancels a handler parked on a request body and releases its stream" {
	var server = (
		expect_ok(serve(
			address: "127.0.0.1:0", handler: buffered(ok_route),
			options: HttpServerOptions(grace: 0.seconds())
		))?
	)
	var client = expect_ok(connect(server.address(), timeout: 2.seconds()).wait())?

	// The head promises a body that never comes, so the handler parks reading it.
	// Cancelling it must free the stream (`make leak-check` counts a leaked stream as a
	// live block).
	(
		expect_ok(
			send(
				client, "POST / HTTP/1.1\r\nHost: t\r\nContent-Length: 100\r\n\r\nab"
			)
		)?
	)
	void sleep(100.milliseconds()).wait()
	server.close()?

	if reply := recv(client, 5.seconds()) {
		text := (reply or Bytes([])).decode_utf8() or ""
		if text.starts_with("HTTP/1.1 200") {
			return error(Error("handler finished instead of being cancelled"))
		}
	}
}

fn expect_file_reply(var conn &Connection) Void! {
	reply := expect_ok(recv(conn, 10.seconds()))?
	text := (reply or Bytes([])).decode_utf8() or ""
	if not text.starts_with("HTTP/1.1 200") {
		return error(Error(f"file handler failed: {text}"))
	}
}

test "serve answers requests while handlers read and write files" {
	var dir = expect_ok(temporary("ms-http-io"))?
	root := dir.path()
	payload := ("0123456789abcdef".repeat(262144)).to_bytes()

	fn io_route(request &HttpRequest) HttpResponse {
		path := f"{root}/slot{request.query}.bin"
		wrote := write_file(path, payload.clone(), replace: true).wait()
		if wrote.is_error() { return HttpResponse(500, "write".to_bytes()) }

		read := read_file(path).wait()
		if read.is_error() { return HttpResponse(500, "read".to_bytes()) }

		return HttpResponse(200, f"{read.get().length()}".to_bytes())
	}

	var server = expect_ok(serve(address: "127.0.0.1:0", handler: buffered(io_route)))?
	var a = expect_ok(connect(server.address(), timeout: 2.seconds()).wait())?
	var b = expect_ok(connect(server.address(), timeout: 2.seconds()).wait())?
	(expect_ok(send(a, "GET /io?1 HTTP/1.1\r\nHost: t\r\nConnection: close\r\n\r\n"))?)
	(expect_ok(send(b, "GET /io?2 HTTP/1.1\r\nHost: t\r\nConnection: close\r\n\r\n"))?)
	expect_file_reply(a)?
	expect_file_reply(b)?
	server.close()?
	dir.close()?
}

fn oversized(var exchange &HttpExchange) Void! {
	return reply(exchange, text(200, "z".repeat(5000)))
}

test "serve answers 500 when a whole response exceeds max_response_bytes" {
	server := (
		expect_ok(serve(
			address: "127.0.0.1:0", handler: oversized,
			options: HttpServerOptions(max_response_bytes: 100)
		))?
	)
	var client = expect_ok(connect(server.address(), timeout: 2.seconds()).wait())?
	(expect_ok(send(client, "GET / HTTP/1.1\r\nHost: t\r\nConnection: close\r\n\r\n"))?)

	reply_bytes := expect_ok(recv(client, 3.seconds()))?
	head := (reply_bytes or Bytes([])).decode_utf8() or ""
	if not head.starts_with("HTTP/1.1 500") {
		return error(Error(f"expected a 500 reply, got: {head}"))
	}
}

fn raw_status(address, request &String) String! {
	var client = expect_ok(connect(address, timeout: 2.seconds()).wait())?
	expect_ok(send(client, request))?

	reply := expect_ok(recv(client, 2.seconds()))?
	text := (reply or Bytes([])).decode_utf8() or ""
	return ok(text.split("\r\n")[0].clone())
}

test "asterisk-form target is accepted only for OPTIONS" {
	server := expect_ok(serve(address: "127.0.0.1:0", handler: buffered(ok_route)))?
	tail := "HTTP/1.1\r\nHost: t\r\nConnection: close\r\n\r\n"
	get := expect_ok(raw_status(server.address(), f"GET * {tail}"))?
	options := expect_ok(raw_status(server.address(), f"OPTIONS * {tail}"))?
	if get != "HTTP/1.1 400 Bad Request" {
		return error(Error(f"GET * answered: {get}"))
	}
	if options != "HTTP/1.1 200 OK" {
		return error(Error(f"OPTIONS * answered: {options}"))
	}
}

test "chunked body rejects bare CR in chunk size line" {
	server := expect_ok(serve(address: "127.0.0.1:0", handler: buffered(ok_route)))?
	req := "POST / HTTP/1.1\r\nHost: t\r\nTransfer-Encoding: chunked\r\n\r\n5;a\rb\r\nhello\r\n0\r\n\r\n"
	status := expect_ok(raw_status(server.address(), req))?
	if status != "HTTP/1.1 400 Bad Request" {
		return error(Error(f"bare CR in chunk size line answered: {status}"))
	}
}

// Answers with the request's header names, in arrival order, and its `Host` values.
fn echo_headers(request &HttpRequest) HttpResponse {
	received := request.headers()
	body := f"{received.names().join(",")} host={received.get_all("host").join("|")}"
	return HttpResponse(status: 200, headers: headers(), body: body.to_bytes())
}

fn raw_body(address, request &String) String! {
	var client = expect_ok(connect(address, timeout: 2.seconds()).wait())?
	expect_ok(send(client, request))?

	reply := expect_ok(recv(client, 2.seconds()))?
	text := (reply or Bytes([])).decode_utf8() or ""
	return ok(text.split("\r\n\r\n")[1].clone())
}

test "request headers keep arrival order and canonical names" {
	server := expect_ok(serve(address: "127.0.0.1:0", handler: buffered(echo_headers)))?
	req := "GET / HTTP/1.1\r\nhost: t\r\nx-one:  a \r\ncontent-TYPE: b\r\nConnection: close\r\n\r\n"
	body := expect_ok(raw_body(server.address(), req))?
	if body != "Host,X-One,Content-Type,Connection host=t" {
		return error(Error(f"headers were: {body}"))
	}
}

test "request headers drop Transfer-Encoding and take Host from an absolute target" {
	server := expect_ok(serve(address: "127.0.0.1:0", handler: buffered(echo_headers)))?
	req := "POST http://other/x HTTP/1.1\r\nHost: t\r\nTransfer-Encoding: chunked\r\nConnection: close\r\n\r\n0\r\n\r\n"
	body := expect_ok(raw_body(server.address(), req))?
	if body != "Connection,Host host=other" {
		return error(Error(f"headers were: {body}"))
	}
}

test "request with an invalid UTF-8 header value is refused" {
	server := expect_ok(serve(address: "127.0.0.1:0", handler: buffered(ok_route)))?
	var client = expect_ok(connect(server.address(), timeout: 2.seconds()).wait())?
	head := "GET / HTTP/1.1\r\nHost: t\r\nX-Bad: ".to_bytes()
	expect_ok(
		send_bytes(
			client, join([head, Bytes([255, 254]), "\r\n\r\n".to_bytes()])
		)
	)?

	reply := expect_ok(recv(client, 2.seconds()))?
	status := ((reply or Bytes([])).decode_utf8() or "").split("\r\n")[0]
	if status != "HTTP/1.1 400 Bad Request" {
		return error(Error(f"invalid UTF-8 value answered: {status}"))
	}
}

fn churn_clients() Int! {
	for step in 0..16 {
		var client = http_client()?
		client.close()?
	}

	return ok(16)
}

test "concurrent http_client sweeps do not deadlock on one scheduler thread" {
	var tasks = List[Promise[Int]]()
	for worker in 0..4 {
		tasks.append(promise(
			churn_clients,
			options: PromiseOptions(placement: Placement.Here, timeout: 5.seconds())
		))
	}

	counts := expect_ok(wait_all(tasks))?
	if counts.length() != 4 {
		return error(Error(f"expected 4 client churn tasks, got {counts.length()}"))
	}
}
// expect-exit: 0
// expect-tests: passed=11 failed=0
