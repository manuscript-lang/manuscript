// conform: tags=testing,tier-io
// conform: phase=test
import (
	Bytes from "@std/bytes.ms",
	HttpClientOptions,
	HttpExchange,
	HttpHeaders,
	HttpMethod,
	HttpRequest,
	HttpResponse,
	HttpServerOptions,
	buffered,
	headers from "@std/net/http.ms",
	RequestOptions, http_client, request, serve from "@std/net/net.ms",
	TlsOptions from "@std/net/tls.ms",
	expect_ok from "@std/test/test.ms",

	http_result, list_headers, text_headers from "./support/http.ms",
)

fn route(request HttpRequest) HttpResponse {
	var cookies = Map[String, String]()
	cookies.add("Set-Cookie", "a=1")
	cookies.add("set-cookie", "b=2")

	fields := match text_headers(cookies) {
		ok(found) => found
		error(cause) => return HttpResponse(
			status: 500,
			headers: headers(),
			body: (cause.message.to_bytes()),
		)
	}

	return HttpResponse(
		status: 200,
		headers: fields,
		body: f"{request.path}|{request.query}".to_bytes(),
	)
}

fn stream_route(var exchange HttpExchange) Void! {
	var chain_1 = Map[String, List[String]]()
	chain_1.add(key: "Set-Cookie", value: ["a=1", "b=2"])

	_sent := exchange.send_headers(status: 200, headers: (list_headers(chain_1)?))?
	_written := (http_result(exchange.write(f"{exchange.path()}|{exchange.query()}"))?)
}

fn check_route(url, expected String) Void! {
	response := (
		expect_ok(
			request(
				method: HttpMethod.Get,
				url: url,
				options: RequestOptions(
					headers: (text_headers(Map[String, String]())?),
					timeout: 2.seconds(),
				),
			)
		)?
	)
	if response.metadata().status != 200 or response.body != expected.to_bytes() {
		return error(Error("path or raw query changed"))
	}
	if ((response.metadata().headers.get_all("SET-cookie")) != ["a=1", "b=2"]) {
		return error(Error("#257 repeated cookies regressed"))
	}
}

fn check_rejected(url String) Void! {
	response := (
		expect_ok(
			request(
				method: HttpMethod.Get,
				url: url,
				options: RequestOptions(
					headers: (text_headers(Map[String, String]())?),
					timeout: 2.seconds(),
				),
			)
		)?
	)
	if response.metadata().status != 400 {
		return error(Error("unsafe or invalid path was dispatched"))
	}
}

fn check_paths(base String) Void! {
	(check_route(url: f"{base}/a%20b", expected: "/a b|")?)
	(check_route(url: f"{base}/%2e%2e/x?y=%2F", expected: "/x|y=%2F")?)
	(check_route(url: f"{base}/a/../b/", expected: "/b/|")?)
	(check_route(url: f"{base}/a%252Fb?x=%2500", expected: "/a%2Fb|x=%2500")?)
	(check_rejected(f"{base}/a%2Fb")?)
	(check_rejected(f"{base}/a%00b")?)
	(check_rejected(f"{base}/bad%ff/../x")?)
}

test "buffered routes validate original input and decode once" {
	server := expect_ok(serve(address: "127.0.0.1:0", handler: buffered(route)))?
	(check_paths(f"http://{server.address()}")?)
}

test "streaming routes validate original input and decode once" {
	server := (
		expect_ok(
			serve(
				address: "127.0.0.1:0",
				handler: stream_route,
				options: HttpServerOptions(tls: null),
			)
		)?
	)
	(check_paths(f"http://{server.address()}")?)
}

fn expect_http_error[T](outcome T!) Void! {
	match outcome {
		ok(_) => return error(Error("invalid URL succeeded"))
		error(cause) => {
			if cause.kind != "EINVAL" {
				return error(Error("malformed URL leaked transport error"))
			}
		}
	}
}

test "buffered and reusable clients reject malformed ports as InvalidInput" {
	headers := (text_headers(Map[String, String]())?)
	body := ""
	(
		expect_http_error(
			request(
				method: HttpMethod.Get,
				url: "http://127.0.0.1:99999/",
				body: body,
				options: RequestOptions(headers: headers.clone()),
			)
		)?
	)

	tls := TlsOptions(
		server_name: "",
		roots_pem: "",
		certificate_pem: "",
		private_key_pem: "",
		alpn: [],
		require_client_certificate: false,
	)
	client := (
		expect_ok(
			http_client(
				HttpClientOptions(
					decompress: false,
					cookies: false,
					tls: tls,
				)
			)
		)?
	)
	(
		expect_http_error(
			client.request(
				method: HttpMethod.Get,
				url: "http://127.0.0.1:65536/",
				headers: headers,
				body: body,
			)
		)?
	)
}

test "buffered and reusable clients reject URLs with an empty host" {
	fields := headers()
	client := expect_ok(http_client(HttpClientOptions()))?

	for address in ["http://:80/", "https://:443/", "http://:/", "https://:/"] {
		(
			expect_http_error(
				request(
					HttpMethod.Get,
					address,
					options: RequestOptions(timeout: 1.seconds()),
				)
			)?
		)
		(
			expect_http_error(
				client.request(
					HttpMethod.Get,
					address,
					fields.clone(),
					timeout: 1.seconds(),
				)
			)?
		)
	}
}
// expect-exit: 0
// expect-tests: passed=4 failed=0
