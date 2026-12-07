// conform: tags=control-flow,faults,formatter,interpolation,modules,optional,scope-cleanup,stdlib-http,stdlib-net,stdlib-sse,stdlib-testing,testing,tier-io,try-result
// conform: phase=test,parse
// conform: origin=tests/e2e/testdata/stdlib/sse-http.ms
import (
	panic from "@std/core.ms",
	ReadStream from "@std/io/io.ms",
	HttpClientOptions,
	HttpExchange,
	HttpMethod,
	HttpServerOptions,
	StreamingResponse,
	headers from "@std/net/http.ms",
	http_client, serve from "@std/net/net.ms",
	SseEvent, sse_events from "@std/net/sse.ms",
	expect_equal, expect_false, fail from "@std/test/test.ms",
)

// Writes a CRLF stream whose chunks split a line ending and a multi-byte scalar.
fn stream_events(var exchange HttpExchange) Void! {
	var sent = headers()
	sent.append("Content-Type", "text/event-stream")?
	exchange.send_headers(200, sent)?
	exchange.write("event: greet\r\ndata: h").get()
	exchange.write_bytes("é".to_bytes().slice(0, 1).get()).get()
	exchange.write_bytes("\u{e9}!\r".to_bytes().slice(1, 4).get()).get()
	exchange.write("\n\r\n: keepalive\n\ndata: second\n\n").get()
}

// Takes the response apart: the body leaves the record at its last use.
fn body_events(move response StreamingResponse) ReadStream[SseEvent] {
	return sse_events(response.body)
}

test "HTTP response bodies decode as SSE and close with the reader" {
	server := serve("127.0.0.1:0", stream_events, HttpServerOptions())?
	client := http_client(HttpClientOptions())?
	response := client.request(
		HttpMethod.Get,
		f"http://{server.address()}/",
		headers(),
	)?
	status := response.metadata.status
	var events = body_events(response)
	first := (events.next()?) or panic("called get() on null")
	second := (events.next()?) or panic("called get() on null")
	if first.event != "greet" or first.data != "h\u{e9}!" {
		return fail(f"first event {first.data}")
	}

	expect_false(second.event != "message" or second.data != "second")?
	expect_false((events.next()?) != null)?
	events.close()?
	expect_equal(status, 200)?
}
// expect-exit: 0
// expect-tests: passed=1 failed=0
