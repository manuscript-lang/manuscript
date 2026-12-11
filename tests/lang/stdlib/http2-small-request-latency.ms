// conform: tags=testing,tier-io
// conform: phase=test
import (
	FetchBody, FetchOptions, FetcherOptions, fetcher from "@std/net/fetch.ms",
	HttpExchange,
	HttpMethod,
	HttpServerOptions,
	read_body,
	reply,
	text from "@std/net/http.ms",
	serve from "@std/net/net.ms",
	TlsOptions from "@std/net/tls.ms",
	expect_ok, expect_true from "@std/test/test.ms",
	monotonic from "@std/time.ms",

	certificate, private_key from "./support/certificates.ms",
)

fn handler(var exchange &HttpExchange) Void! {
	body := read_body(exchange)?
	return reply(exchange, text(200, f"{body.length()}"))
}

// A reply written as two small TLS records must not wait for the client's delayed ACK
// (Nagle without TCP_NODELAY cost about 40 ms per request). Fifty requests took over
// two seconds then; they take a few milliseconds now.
test "small HTTP/2 requests on one connection do not wait for a delayed ACK" {
	server_tls := TlsOptions(
		certificate_pem: certificate(), private_key_pem: private_key(),
		alpn: ["h2", "http/1.1"]
	)
	client_tls := TlsOptions(roots_pem: certificate(), alpn: ["h2", "http/1.1"])
	server := (
		expect_ok(serve(
			address: "127.0.0.1:0", handler: handler,
			options: HttpServerOptions(tls: server_tls)
		))?
	)
	client := expect_ok(fetcher(FetcherOptions(tls: client_tls)))?
	url := f"https://{server.address()}/small"
	options := FetchOptions(
		method: HttpMethod.Post, body: FetchBody.Text("hello world")
	)
	void expect_ok(client.fetch(url, options).wait())?

	started := monotonic()
	for i in 0..50 {
		void expect_ok(client.fetch(url, options).wait())?
	}

	secs := monotonic().difference(started).to_seconds()
	expect_true(secs < 1.0)?
}
// expect-exit: 0
// expect-tests: passed=1 failed=0
