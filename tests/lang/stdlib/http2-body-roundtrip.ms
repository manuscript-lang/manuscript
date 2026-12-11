// conform: tags=testing,tier-io
// conform: phase=test
import (
	Bytes from "@std/bytes.ms",
	FetchBody, FetchOptions, FetcherOptions, fetcher from "@std/net/fetch.ms",
	HttpExchange,
	HttpMethod,
	HttpServerOptions,
	read_body,
	reply,
	text from "@std/net/http.ms",
	serve from "@std/net/net.ms",
	TlsOptions from "@std/net/tls.ms",
	expect_equal, expect_ok from "@std/test/test.ms",

	certificate, private_key from "./support/certificates.ms",
)

fn handler(var exchange &HttpExchange) Void! {
	body := exchange.body(null)?
	again := exchange.body(null)?
	if again.length() != body.length() { return error(Error("body changed")) }

	return reply(exchange, text(200, f"{body.length()}:{"x".repeat(300000)}"))
}

test "HTTP/2 carries a large request body and a large response body" {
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
	payload := "p".repeat(1000000)
	reply_ := expect_ok(
		client.fetch(
			f"https://{server.address()}/echo",
			FetchOptions(method: HttpMethod.Post, body: FetchBody.Text(payload))
		).wait()
	)?
	expect_equal(reply_.head.protocol, "HTTP/2.0")?

	got := expect_ok(reply_.text())?
	expect_equal(got.length(), 300008)?
	expect_equal(got.view_bytes().view(0, 8).decode_utf8() or "", "1000000:")?
}
// expect-exit: 0
// expect-tests: passed=1 failed=0
