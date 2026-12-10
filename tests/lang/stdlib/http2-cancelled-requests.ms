// conform: tags=testing,tier-io
// conform: phase=test
import (
	PromiseOptions from "@std/concurrency/promise.ms",
	FetchOptions, FetcherOptions, fetcher from "@std/net/fetch.ms",
	HttpExchange, HttpServerOptions, reply, text from "@std/net/http.ms",
	serve from "@std/net/net.ms",
	TlsOptions from "@std/net/tls.ms",
	memory_usage from "@std/os/system.ms",
	expect_equal, expect_ok from "@std/test/test.ms",
	sleep from "@std/time.ms",

	certificate, private_key from "./support/certificates.ms",
)

fn handler(var exchange &HttpExchange) Void! {
	if exchange.path() == "/hang" {
		sleep(30.seconds()).wait()?
		return ok()
	}

	return reply(exchange, text(200, "ok"))
}

test "requests cancelled on a shared HTTP/2 connection release their streams" {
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
	base := f"https://{server.address()}"
	first := expect_ok(client.fetch(f"{base}/ok", FetchOptions(timeout: null)).wait())?
	expect_equal(first.head.protocol, "HTTP/2.0")?

	// Each cancelled request used to stay open on the connection, so the peer's stream
	// limit filled and later requests failed.
	for i in 0..400 {
		void client.fetch(f"{base}/hang", FetchOptions(timeout: null)).with(
			options: PromiseOptions(timeout: 1.milliseconds())
		).wait()
	}

	after := (
		expect_ok(
			client.fetch(
				f"{base}/ok", FetchOptions(timeout: 5.seconds())
			).wait()
		)?
	)
	(expect_equal(expect_ok(after.text())?, "ok")?)

	before := (expect_ok(memory_usage())?).heap_used
	for i in 0..1000 {
		void client.fetch(f"{base}/hang", FetchOptions(timeout: null)).with(
			options: PromiseOptions(timeout: 1.milliseconds())
		).wait()
	}

	// A cancelled stream's queue and headers leaked about 600 bytes each. A request
	// that leaks nothing still costs up to about 60 bytes here: the timer of each
	// handler's 30 second sleep stays queued until it is due, and the lists that hold
	// such entries double as they grow. The limit sits between the two.
	now := (expect_ok(memory_usage())?).heap_used
	grown := if now > before { now - before } else { 0 }
	if grown > 1000 * 200 {
		return error(Error(f"heap grew {grown} bytes over 1000 cancelled requests"))
	}
}
// expect-exit: 0
// expect-tests: passed=1 failed=0
