// conform: tags=testing,tier-io
// conform: phase=test
import (
	panic from "@std/core.ms",
	HttpRequest, HttpResponse, HttpServerOptions, buffered,
	headers from "@std/net/http.ms",
	connect, serve from "@std/net/net.ms",
	expect_equal, expect_ok from "@std/test/test.ms",

	recv, send from "./support/conn.ms",
)

fn echo_route(request &HttpRequest) HttpResponse {
	return HttpResponse(status: 200, headers: headers(), body: request.body.clone())
}

test "keep-alive clears oversized chunked body buffer before the next request" {
	server := (
		expect_ok(serve(
			address: "127.0.0.1:0", handler: buffered(echo_route),
			options: HttpServerOptions(max_body_bytes: 16)
		))?
	)
	var client = expect_ok(connect(server.address(), timeout: 2.seconds()).wait())?

	// Request 1: chunked body exceeding max_body_bytes (20 > 16), sent in one write so
	// decoding finishes with decoded_pos == 0 before the limit check rejects it with
	// 413.
	req1 := (
		"POST /one HTTP/1.1\r\n" + "Host: t\r\n" + "Transfer-Encoding: chunked\r\n"
		+ "\r\n" + "14\r\n" + "SECRET_OVER_LIMIT_XX\r\n" + "0\r\n\r\n"
	)
	expect_ok(send(client, req1))?

	resp1 := expect_ok(recv(client, 3.seconds()))?
	text1 := (resp1 or panic("expected 413 response")).decode_utf8() or ""
	if not text1.starts_with("HTTP/1.1 413") {
		return error(Error(f"expected 413 for oversized chunked body, got: {text1}"))
	}

	// Request 2 on the same keep-alive connection must NOT observe Request 1's buffered
	// bytes.
	req2 := (
		"POST /two HTTP/1.1\r\n" + "Host: t\r\n" + "Content-Length: 2\r\n"
		+ "Connection: close\r\n" + "\r\n" + "ok"
	)
	expect_ok(send(client, req2))?

	resp2 := expect_ok(recv(client, 3.seconds()))?
	text2 := (resp2 or panic("expected 200 response")).decode_utf8() or ""
	if not text2.starts_with("HTTP/1.1 200") {
		return error(Error(f"expected 200 for second keep-alive request, got: {text2}"))
	}

	expect_equal(text2.ends_with("\r\n\r\nok"), true)?
}
