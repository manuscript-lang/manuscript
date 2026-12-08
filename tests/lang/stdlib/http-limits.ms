// conform: tags=testing,tier-io
// conform: phase=test
import (
	Bytes from "@std/bytes.ms",
	panic from "@std/core.ms",
	HttpClientOptions,
	HttpMethod,
	HttpRequest,
	HttpResponse,
	HttpServerOptions,
	buffered,
	headers from "@std/net/http.ms",
	connect, http_client, serve from "@std/net/net.ms",
	expect_equal, expect_error, expect_ok from "@std/test/test.ms",

	recv, send from "./support/conn.ms",
)

fn ok_route(request HttpRequest) HttpResponse {
	return HttpResponse(status: 200, headers: headers(), body: "ok".to_bytes())
}

fn large_header_route(request HttpRequest) HttpResponse {
	var fields = headers()
	_added := fields.append("X-Large", "b".repeat(150000))
	return HttpResponse(status: 200, headers: fields, body: "ok".to_bytes())
}

test "serve caps the request header block" {
	server := expect_ok(serve(address: "127.0.0.1:0", handler: buffered(ok_route)))?
	var client = expect_ok(connect(server.address(), timeout: 2.seconds()).wait())?
	filler := "a".repeat(2000000)
	head := f"GET / HTTP/1.1\r\nHost: t\r\nConnection: close\r\nX: {filler}\r\n\r\n"

	// The server may answer and close before the whole head is written.
	_written := send(client, head)
	reply := expect_ok(recv(client, 5.seconds()))?
	text := (reply or panic("called get() on null")).decode_utf8() or ""
	if not text.starts_with(
		"HTTP/1.1 431"
	) { return error(Error(f"oversized header block was not rejected: {text}")) }
}

test "serve accepts a request with 200 header fields and then a small one on the same connection" {
	server := expect_ok(serve(address: "127.0.0.1:0", handler: buffered(ok_route)))?
	var client = expect_ok(connect(server.address(), timeout: 2.seconds()).wait())?
	var head = "GET / HTTP/1.1\r\nHost: t\r\n"
	for i in 0..200 { head += f"X-Field-{i}: value-{i}\r\n" }
	expect_ok(send(client, head + "\r\n"))?

	first := expect_ok(recv(client, 3.seconds()))?
	first_text := (first or panic("called get() on null")).decode_utf8() or ""
	if not first_text.starts_with(
		"HTTP/1.1 200"
	) { return error(Error(f"200 headers were rejected: {first_text}")) }

	expect_ok(send(client, "GET / HTTP/1.1\r\nHost: t\r\nConnection: close\r\n\r\n"))?

	second := expect_ok(recv(client, 3.seconds()))?
	second_text := (second or panic("called get() on null")).decode_utf8() or ""
	if not second_text.starts_with(
		"HTTP/1.1 200"
	) { return error(Error(f"the next request failed: {second_text}")) }
}

test "serve timeout closes idle connections" {
	handler := ok_route
	server := (
		expect_ok(
			serve(
				address: "127.0.0.1:0",
				handler: buffered(handler),
				options: HttpServerOptions(timeout: 300.milliseconds()),
			)
		)?
	)
	var silent = expect_ok(connect(server.address(), timeout: 2.seconds()).wait())?
	closed := expect_ok(recv(silent, 3.seconds()))?
	_data := closed
	if _data != null { return error(Error("silent connection was answered")) }

	silent.close()?

	var reused = expect_ok(connect(server.address(), timeout: 2.seconds()).wait())?
	expect_ok(send(reused, "GET / HTTP/1.1\r\nHost: t\r\n\r\n"))?

	first := expect_ok(recv(reused, 2.seconds()))?
	answered := first or Bytes([])
	if answered.is_empty() { return error(Error("no response")) }

	after := expect_ok(recv(reused, 3.seconds()))?
	_data := after
	if _data != null { return error(Error("idle keep-alive connection stayed open")) }
}

test "serve rejects a zero request timeout" {
	failure := expect_error(
		serve(
			address: "127.0.0.1:0",
			handler: buffered(ok_route),
			options: HttpServerOptions(timeout: 0.seconds()),
		)
	)?
	expect_equal(failure, Error("invalid input", kind: "EINVAL"))?
}

test "client honors response headers above 100 KiB up to max_header_bytes" {
	server := (
		expect_ok(
			serve(
				address: "127.0.0.1:0",
				handler: buffered(large_header_route),
			)
		)?
	)
	url := f"http://{server.address()}/"
	client := expect_ok(http_client())?
	response := expect_ok(client.request(method: HttpMethod.Get, url: url))?
	expect_equal(response.metadata.status, 200)?

	received := response.metadata.headers.get("X-Large") or ""
	expect_equal(received.length(), 150000)?

	capped := expect_ok(http_client(HttpClientOptions(max_header_bytes: 65536)))?
	_rejected := expect_error(capped.request(method: HttpMethod.Get, url: url))?
}
// expect-exit: 0
// expect-tests: passed=5 failed=0
