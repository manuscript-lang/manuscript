// HTTP/2 server throughput: one keep-alive h2 connection, many small requests with a
// small body, then a few large responses. Prints requests per second.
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
	monotonic from "@std/time.ms",

	certificate, private_key from "./certificates.ms",
)

fn handler(var exchange &HttpExchange) Void! {
	body := read_body(exchange)?
	if exchange.path() == "/big" {
		return reply(exchange, text(200, "x".repeat(1000000)))
	}

	return reply(exchange, text(200, f"{body.length()}"))
}

fn main() Void! {
	server_tls := TlsOptions(
		certificate_pem: certificate(), private_key_pem: private_key(),
		alpn: ["h2", "http/1.1"]
	)
	client_tls := TlsOptions(roots_pem: certificate(), alpn: ["h2", "http/1.1"])
	server := serve(
		address: "127.0.0.1:0", handler: handler,
		options: HttpServerOptions(tls: server_tls)
	)?
	client := fetcher(FetcherOptions(tls: client_tls))?
	base := f"https://{server.address()}"
	small := FetchOptions(method: HttpMethod.Post, body: FetchBody.Text("hello world"))
	void client.fetch(f"{base}/warm", small).wait()?

	var started = monotonic()
	for i in 0..200 {
		void client.fetch(f"{base}/small", small).wait()?
	}

	small_secs := monotonic().difference(started).to_seconds()
	print(f"small: {200.0 / small_secs} req/s")
	started = monotonic()
	for i in 0..200 {
		void client.fetch(f"{base}/big", FetchOptions()).wait()?
	}

	big_secs := monotonic().difference(started).to_seconds()
	print(f"big: {200.0 / big_secs} req/s")
}
