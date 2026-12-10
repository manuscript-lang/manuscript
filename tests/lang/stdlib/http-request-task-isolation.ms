// conform: tags=testing,stdlib-http,stdlib-net,tier-io
// conform: phase=test
import (
	Bytes from "@std/bytes.ms",
	panic from "@std/core.ms",
	HttpExchange,
	HttpRequest,
	HttpResponse,
	HttpServerOptions,
	buffered,
	headers from "@std/net/http.ms",
	Connection, connect, serve from "@std/net/net.ms",
	expect_ok from "@std/test/test.ms",
	sleep from "@std/time.ms",

	recv, send from "./support/conn.ms",
)

fn route(request &HttpRequest) HttpResponse {
	if request.path == "/big" {
		return HttpResponse(
			status: 200,
			headers: headers(),
			body: "x".repeat(1000).to_bytes(),
		)
	}
	return HttpResponse(status: 200, headers: headers(), body: "ok".to_bytes())
}

fn get(address, path &String) String! {
	var client = connect(address, timeout: 2.seconds()).wait()?
	send(client, f"GET {path} HTTP/1.1\r\nHost: t\r\nConnection: close\r\n\r\n")?

	reply := recv(client, 3.seconds())?
	return ok((reply or Bytes([])).decode_utf8() or "")
}

test "a response over the limit fails its request and the server answers the next" {
	server := (
		expect_ok(
			serve(
				address: "127.0.0.1:0",
				handler: buffered(route),
				options: HttpServerOptions(max_response_bytes: 100),
			)
		)?
	)

	for i in 0..5 {
		big := get(server.address(), "/big")?
		if not big.starts_with(
			"HTTP/1.1 500"
		) { return error(Error(f"over the limit: {big}")) }

		small := get(server.address(), "/small")?
		if not small.starts_with(
			"HTTP/1.1 200"
		) { return error(Error(f"after: {small}")) }
	}
}

fn hanging(var exchange &HttpExchange) Void! {
	sleep(30.seconds()).wait()?
}

test "closing in the turn a request task was started ends it and returns" {
	for i in 0..20 {
		var server = (
			expect_ok(
				serve(
					address: "127.0.0.1:0",
					handler: hanging,
					options: HttpServerOptions(grace: 0.seconds()),
				)
			)?
		)
		var client = expect_ok(connect(server.address(), timeout: 2.seconds()).wait())?
		send(client, "GET / HTTP/1.1\r\nHost: t\r\n\r\n")?

		// The request may or may not have reached a handler yet; close must not wait
		// for it.
		expect_ok(server.close())?
	}
}

fn fault_or_ok(request &HttpRequest) HttpResponse {
	if request.path == "/fault" {
		panic("boom")
	}
	if request.path == "/slow" {
		void sleep(2.seconds()).wait()
	}
	return HttpResponse(status: 200, headers: headers(), body: "ok".to_bytes())
}

fn read_until(var client &Connection, marker &String) String! {
	var text = ""

	while not text.contains(marker) {
		chunk := recv(client, 3.seconds())?
		if chunk == null { break }

		text = f"{text}{(chunk.decode_utf8() or "")}"
	}

	return ok(text)
}

test "a fault on a keep-alive connection answers 500 and the same connection serves the next" {
	var server = (
		expect_ok(
			serve(address: "127.0.0.1:0", handler: buffered(fault_or_ok))
		)?
	)
	var client = expect_ok(connect(server.address(), timeout: 2.seconds()).wait())?
	send(client, "GET /fault HTTP/1.1\r\nHost: t\r\n\r\n")?

	first := read_until(client, "request failed\n")?
	if not first.starts_with(
		"HTTP/1.1 500"
	) { return error(Error(f"expected 500, got: {first}")) }

	send(client, "GET /ok HTTP/1.1\r\nHost: t\r\nConnection: close\r\n\r\n")?

	second := read_until(client, "\r\n\r\nok")?
	if not second.starts_with(
		"HTTP/1.1 200"
	) { return error(Error(f"expected 200 on same connection, got: {second}")) }

	void client.close()
	expect_ok(server.close())?
}

test "a request timeout on a keep-alive connection answers 504 and the same connection serves the next" {
	var server = (
		expect_ok(
			serve(
				address: "127.0.0.1:0",
				handler: buffered(fault_or_ok),
				options: HttpServerOptions(timeout: 150.milliseconds()),
			)
		)?
	)
	var client = expect_ok(connect(server.address(), timeout: 2.seconds()).wait())?
	send(client, "GET /slow HTTP/1.1\r\nHost: t\r\n\r\n")?

	first := read_until(client, "request failed\n")?
	if not first.starts_with(
		"HTTP/1.1 504"
	) { return error(Error(f"expected 504, got: {first}")) }

	send(client, "GET /ok HTTP/1.1\r\nHost: t\r\nConnection: close\r\n\r\n")?

	second := read_until(client, "\r\n\r\nok")?
	if not second.starts_with(
		"HTTP/1.1 200"
	) { return error(Error(f"expected 200 on same connection, got: {second}")) }

	void client.close()
	expect_ok(server.close())?
}
// expect-exit: 0
// expect-tests: passed=4 failed=0
// expect-stderr: HTTP stream handler fault: boom
// expect-stderr:   at http-request-task-isolation.ms:88 in fault_or_ok
