// conform: tags=testing,tier-io
// conform: phase=test
import (
	Bytes from "@std/bytes.ms",
	panic from "@std/core.ms",
	FetchOptions, FetcherOptions, fetcher from "@std/net/fetch.ms",
	HttpClient,
	HttpClientOptions,
	HttpExchange,
	HttpHeaders,
	HttpMethod,
	HttpRequest,
	HttpResponse,
	HttpServerOptions,
	RequestOptions,
	buffered,
	headers,
	reply,
	text from "@std/net/http.ms",
	http_client, request, serve from "@std/net/net.ms",
	TlsOptions from "@std/net/tls.ms",
	expect_equal, expect_false, expect_ok, expect_true, fail from "@std/test/test.ms",

	certificate, private_key from "./support/certificates.ms",
	read_to_end, recv, send, send_bytes from "./support/conn.ms",
)

fn repeated_headers() HttpHeaders! {
	var fields = headers()
	void expect_ok(fields.append("x-dup", "first"))?
	void expect_ok(fields.append("X-Dup", "second"))?
	void (
		expect_ok(
			fields.append(
				"Set-Cookie", "a=1; Expires=Wed, 21 Oct 2037 07:28:00 GMT"
			)
		)?
	)
	void expect_ok(fields.append("set-cookie", "b=2"))?
	return ok(fields)
}

fn header_failure(message &String) HttpResponse {
	return HttpResponse(status: 500, headers: headers(), body: message.to_bytes())
}

fn handle_headers(request &HttpRequest) HttpResponse {
	if request.method != HttpMethod.Get {
		return header_failure("typed request method")
	}

	received := request.headers().get_all("X-DUP")
	if received != ["first", "second"] {
		return header_failure("case-insensitive received fields")
	}

	var fields = match repeated_headers() {
		ok(found) => found
		error(cause) => return header_failure(cause.message)
	}

	return HttpResponse(status: 200, headers: fields, body: "ok".to_bytes())
}

test "one header type preserves repeated values through buffered requests" {
	server := (
		expect_ok(serve(
			address: "127.0.0.1:0", handler: buffered(handle_headers),
			options: HttpServerOptions(max_requests: 2)
		))?
	)
	response := (
		expect_ok(request(
			method: HttpMethod.Get, url: f"http://{server.address()}/",
			options: RequestOptions(headers: (repeated_headers()?))
		))?
	)
	var metadata = response.metadata().clone()
	expect_equal(metadata.status, 200)?
	expect_equal(metadata.headers.get_all("x-dup"), ["first", "second"])?
	expect_false(
		(
			(metadata.headers.get_all("SET-COOKIE")) != [
				"a=1; Expires=Wed, 21 Oct 2037 07:28:00 GMT", "b=2"
			]
		)
	)?

	// The clone is independent: appending to it leaves the response's headers as
	// received.
	void (expect_ok(metadata.headers.append("x-dup", "third"))?)
	expect_equal(metadata.headers.get_all("X-Dup"), ["first", "second", "third"])?
	expect_false(
		((response.metadata().headers.get_all("X-Dup")) != ["first", "second"])
	)?
}

fn echo_headers(var exchange &HttpExchange) Void! {
	received := exchange.headers()
	if received.get_all("X-DUP") != ["first", "second"] {
		return error(Error("invalid data", kind: "EBADMSG"))
	}

	var output = received.clone()
	output.remove("Connection")
	output.remove("Content-Length")
	return exchange.send_headers(status: 200, headers: output)
}

test "streaming proxy uses the same byte-valued header type" {
	server := (
		expect_ok(serve(
			address: "127.0.0.1:0", handler: echo_headers,
			options: HttpServerOptions(tls: null)
		))?
	)
	response := (
		expect_ok(request(
			method: HttpMethod.Get, url: f"http://{server.address()}/",
			options: RequestOptions(headers: (repeated_headers()?))
		))?
	)
	expect_false(
		((response.metadata().headers.get_all("x-DUP")) != ["first", "second"])
	)?
}

test "lookup returns membership and clone separates it" {
	var fields = (repeated_headers()?)
	void expect_ok(fields.append("x-dup", "third"))?

	values := fields.get_all("X-DUP")
	expect_equal(values.length(), 3)?

	var copy = fields.clone()
	void expect_ok(copy.append("x-dup", "copy"))?
	expect_equal(fields.get_all("x-dup").length(), 3)?
	expect_true(not fields.contains("missing"))?
	void expect_ok(fields.append("K", "ASCII"))?
	expect_true(not fields.contains("K"))?
	fields.remove("X-DUP")
	void expect_ok(fields.append("X-Dup", "new"))?
	expect_false(fields.get_all("x-dup").length() != 1)?
}

test "string lookup leaves out values that are not UTF-8" {
	var fields = headers()
	void expect_ok(fields.append("Raw", "first"))?
	void expect_ok(fields.append_bytes("raw", Bytes(values: [255])))?
	expect_equal(fields.get_all("RAW"), ["first"])?
	expect_equal(fields.get("RAW"), "first")?
	expect_equal(fields.get("missing"), null)?
	(
		expect_equal(
			(fields.get_all_bytes("RAW") or panic("called get() on null")).length(), 2
		)?
	)

	match fields.append("bad name", "value") {
		ok(_) => return fail("malformed name accepted")
		error(cause) => {
			expect_equal(cause, Error("invalid input", kind: "EINVAL"))?
		}
	}
}

test "empty options and an omitted request body use checked defaults" {
	client_options := HttpClientOptions()
	expect_false(client_options.decompress or client_options.cookies)?
	expect_true(HttpServerOptions().tls == null)?

	server := (
		expect_ok(serve(
			address: "127.0.0.1:0", handler: echo_headers, options: HttpServerOptions()
		))?
	)
	client := expect_ok(http_client(options: HttpClientOptions()))?
	response := (
		expect_ok(client.request(
			method: HttpMethod.Get, url: f"http://{server.address()}/",
			options: RequestOptions(headers: (repeated_headers()?))
		))?
	)
	expect_equal(response.metadata.status, 200)?
}

fn cookie_handler(var exchange &HttpExchange) Void! {
	var fields = headers()

	if exchange.path() == "/set" {
		void fields.append(
			"Set-Cookie", "a=live; Path=/; Expires=Fri Jan  1 00:00:00 2100"
		)?
	} else if exchange.path() == "/rfc850" {
		void fields.append(
			"Set-Cookie", "a=gone; Path=/; Expires=Thursday, 01-Jan-1970 00:00:01 GMT"
		)?
	} else if exchange.path() == "/asctime" {
		void fields.append(
			"Set-Cookie", "a=gone; Path=/; Expires=Thu Jan  1 00:00:01 1970"
		)?
	}

	cookie := exchange.headers().get_all("Cookie").join("; ")
	return exchange.send(200, fields, cookie.to_bytes())
}

fn echoed_cookie(client &HttpClient, url &String) String! {
	var response = client.request(
		HttpMethod.Get, url, options: RequestOptions(timeout: 3.seconds())
	)?
	var text = ""
	for chunk in response.body {
		text += (chunk.decode_utf8() or panic("called get() on null"))
	}
	response.close()?
	return ok(text)
}

test "legacy Expires removes a cookie before the next request" {
	server := serve(
		"127.0.0.1:0", cookie_handler, HttpServerOptions(timeout: 3.seconds())
	)?
	client := http_client(HttpClientOptions(cookies: true))?
	url := f"http://{server.address()}"

	for path in ["/rfc850", "/asctime"] {
		void echoed_cookie(client, f"{url}/set")?
		expect_equal(echoed_cookie(client, f"{url}{path}")?, "a=live")?
		expect_equal(echoed_cookie(client, f"{url}/echo")?, "")?
	}
}

// The names a request carried that start with `x-`, in the order and case received.
fn custom_names(var exchange &HttpExchange) Void! {
	var names List[String] = []
	for name in exchange.headers().names() {
		if name.starts_with("x-") { names.append(name) }
	}

	var out = headers()
	void out.append("X-Mid", "1")
	void out.append("x-First", "2")
	void out.append("X-Last", "3")
	return exchange.send(200, out, names.join(",").to_bytes())
}

test "HTTP/2 requests keep wire order and lowercase names, and responses keep insertion order" {
	server_tls := TlsOptions(
		certificate_pem: certificate(), private_key_pem: private_key(),
		alpn: ["h2", "http/1.1"]
	)
	client_tls := TlsOptions(roots_pem: certificate(), alpn: ["h2", "http/1.1"])
	server := (
		expect_ok(serve(
			address: "127.0.0.1:0", handler: custom_names,
			options: HttpServerOptions(tls: server_tls)
		))?
	)
	client := expect_ok(fetcher(FetcherOptions(tls: client_tls)))?
	var sent = headers()
	void expect_ok(sent.append("X-Zeta", "1"))?
	void expect_ok(sent.append("X-Alpha", "2"))?
	void expect_ok(sent.append("X-Mid", "3"))?

	response := (
		expect_ok(
			client.fetch(
				f"https://{server.address()}/", FetchOptions(headers: sent)
			).wait()
		)?
	)
	expect_equal(response.head.protocol, "HTTP/2.0")?
	expect_equal(expect_ok(response.text())?, "x-zeta,x-alpha,x-mid")?

	names := response.head.headers.names().filter(
		name => name.lower().starts_with("x-")
	)
	expect_equal(names.map(name => name.lower()), ["x-mid", "x-first", "x-last"])?
}
// expect-exit: 0
// expect-tests: passed=7 failed=0
