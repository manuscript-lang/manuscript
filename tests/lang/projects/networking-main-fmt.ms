// conform: tags=control-flow,formatter,generics,interpolation,match,modules,optional,parser,stdlib-http,stdlib-io,stdlib-net,stdlib-testing,stdlib-tls,stdlib-websocket,tier-io,try-result,scope-cleanup
// conform: phase=parse
// conform: origin=tests/e2e/testdata/projects/networking/main.ms
import (
	HttpClientOptions,
	HttpExchange,
	HttpMethod,
	HttpServerOptions,
	RequestOptions,
	buffered,
	headers from "@std/net/http.ms",
	http_client, serve, web_socket from "@std/net/net.ms",
	TlsOptions from "@std/net/tls.ms",
	WebSocketOptions from "@std/net/websocket.ms",
	expect_equal, expect_false, expect_true, fail from "@std/test/test.ms",
)

fn echo(var exchange &HttpExchange) Void! {
	if exchange.path() == "/ws" {
		var socket = exchange.upgrade(
			allowed_origins: [], subprotocols: ["echo"], max_message_bytes: 1024
		)?

		match socket.receive()? {
			message => {
				_sent := socket.send_bytes(data: message.data, text: message.text)?
			}
			null => {
				return ok()
			}
		}

		socket.close()?
		return ok()
	}

	var fields = headers()
	_appended := fields.append("X-Test", "stream")?
	_started := exchange.send_headers(status: 200, headers: fields)?

	match exchange.write("hello from streaming Manuscript") {
		ok(_) => {
			return ok()
		}
		error(_) => {
			return error(Error("write failed", kind: "EIO"))
		}
	}
}

fn exercise() Void! {
	tls := TlsOptions(
		server_name: "", roots_pem: "", certificate_pem: "", private_key_pem: "",
		alpn: [], require_client_certificate: false
	)
	server_options := HttpServerOptions(
		max_requests: 8, max_body_bytes: 1024, max_response_bytes: 1024,
		max_header_bytes: 65536, timeout: 3.seconds(), grace: 0.milliseconds(),
		tls: null
	)
	var server = serve(address: "127.0.0.1:0", handler: echo, options: server_options)?
	client_options := HttpClientOptions(
		max_redirects: 2, max_idle_connections: 4, max_header_bytes: 65536,
		idle_timeout: 10.seconds(), decompress: true, cookies: true, tls: tls.clone()
	)
	var client = http_client(options: client_options)?
	response := client.request(
		method: HttpMethod.Get, url: f"http://{server.address()}/",
		options: RequestOptions(max_bytes: 1024, timeout: 2.seconds())
	)?
	expect_equal(response.metadata().status, 200)?

	part := match response.read(max_bytes: 1024) {
		ok(part) => part
		error(_) => {
			return fail(message: "Unexpected case")
		}
	}

	match part {
		data => {
			expect_false(not (data.decode_utf8() == "hello from streaming Manuscript"))?
		}
		null => {
			return fail(message: "Unexpected case")
		}
	}

	client.close()?

	websocket_options := WebSocketOptions(
		max_message_bytes: 1024, timeout: 2.seconds(), tls: tls, compression: false
	)
	socket := web_socket(
		url: f"ws://{server.address()}/ws", headers: headers(), subprotocols: ["echo"],
		options: websocket_options
	)?
	expect_equal(socket.subprotocol(), "echo")?

	_sent := socket.send(data: "echo me")?

	match socket.receive()? {
		message => {
			expect_true(message.text)?
			expect_equal(message.data.decode_utf8(), "echo me")?
		}
		null => {
			return fail(message: "Unexpected case")
		}
	}

	server.close()?
}

export fn main() Int {
	match exercise() {
		ok(_) => {
			return 0
		}
		error(_) => {
			return 1
		}
	}
}
// expect-format: rewritten
// expect-formatted: import (
// expect-formatted: \tHttpClientOptions, HttpExchange, HttpMethod, HttpServerOptions, RequestOptions,
// expect-formatted: \tbuffered, headers from "@std/net/http.ms",
// expect-formatted: \thttp_client, serve, web_socket from "@std/net/net.ms",
// expect-formatted: \tTlsOptions from "@std/net/tls.ms",
// expect-formatted: \tWebSocketOptions from "@std/net/websocket.ms",
// expect-formatted: \texpect_equal, expect_false, expect_true, fail from "@std/test/test.ms",
// expect-formatted: )
// expect-formatted:
// expect-formatted: fn echo(var exchange &HttpExchange) Void! {
// expect-formatted: \tif exchange.path() == "/ws" {
// expect-formatted: \t\tvar socket = exchange.upgrade(
// expect-formatted: \t\t\tallowed_origins: [], subprotocols: ["echo"], max_message_bytes: 1024
// expect-formatted: \t\t)?
// expect-formatted:
// expect-formatted: \t\tmatch socket.receive()? {
// expect-formatted: \t\t\tmessage => {
// expect-formatted: \t\t\t\t_sent := socket.send_bytes(data: message.data, text: message.text)?
// expect-formatted: \t\t\t}
// expect-formatted: \t\t\tnull => {
// expect-formatted: \t\t\t\treturn ok()
// expect-formatted: \t\t\t}
// expect-formatted: \t\t}
// expect-formatted:
// expect-formatted: \t\tsocket.close()?
// expect-formatted: \t\treturn ok()
// expect-formatted: \t}
// expect-formatted:
// expect-formatted: \tvar fields = headers()
// expect-formatted: \t_appended := fields.append("X-Test", "stream")?
// expect-formatted: \t_started := exchange.send_headers(status: 200, headers: fields)?
// expect-formatted:
// expect-formatted: \tmatch exchange.write("hello from streaming Manuscript") {
// expect-formatted: \t\tok(_) => {
// expect-formatted: \t\t\treturn ok()
// expect-formatted: \t\t}
// expect-formatted: \t\terror(_) => {
// expect-formatted: \t\t\treturn error(Error("write failed", kind: "EIO"))
// expect-formatted: \t\t}
// expect-formatted: \t}
// expect-formatted: }
// expect-formatted:
// expect-formatted: fn exercise() Void! {
// expect-formatted: \ttls := TlsOptions(
// expect-formatted: \t\tserver_name: "", roots_pem: "", certificate_pem: "", private_key_pem: "",
// expect-formatted: \t\talpn: [], require_client_certificate: false
// expect-formatted: \t)
// expect-formatted: \tserver_options := HttpServerOptions(
// expect-formatted: \t\tmax_requests: 8, max_body_bytes: 1024, max_response_bytes: 1024,
// expect-formatted: \t\tmax_header_bytes: 65536, timeout: 3.seconds(), grace: 0.milliseconds(),
// expect-formatted: \t\ttls: null
// expect-formatted: \t)
// expect-formatted: \tvar server = serve(address: "127.0.0.1:0", handler: echo, options: server_options)?
// expect-formatted: \tclient_options := HttpClientOptions(
// expect-formatted: \t\tmax_redirects: 2, max_idle_connections: 4, max_header_bytes: 65536,
// expect-formatted: \t\tidle_timeout: 10.seconds(), decompress: true, cookies: true, tls: tls.clone()
// expect-formatted: \t)
// expect-formatted: \tvar client = http_client(options: client_options)?
// expect-formatted: \tresponse := client.request(
// expect-formatted: \t\tmethod: HttpMethod.Get, url: f"http://{server.address()}/",
// expect-formatted: \t\toptions: RequestOptions(max_bytes: 1024, timeout: 2.seconds())
// expect-formatted: \t)?
// expect-formatted: \texpect_equal(response.metadata().status, 200)?
// expect-formatted:
// expect-formatted: \tpart := match response.read(max_bytes: 1024) {
// expect-formatted: \t\tok(part) => part
// expect-formatted: \t\terror(_) => {
// expect-formatted: \t\t\treturn fail(message: "Unexpected case")
// expect-formatted: \t\t}
// expect-formatted: \t}
// expect-formatted:
// expect-formatted: \tmatch part {
// expect-formatted: \t\tdata => {
// expect-formatted: \t\t\texpect_false(not (data.decode_utf8() == "hello from streaming Manuscript"))?
// expect-formatted: \t\t}
// expect-formatted: \t\tnull => {
// expect-formatted: \t\t\treturn fail(message: "Unexpected case")
// expect-formatted: \t\t}
// expect-formatted: \t}
// expect-formatted:
// expect-formatted: \tclient.close()?
// expect-formatted:
// expect-formatted: \twebsocket_options := WebSocketOptions(
// expect-formatted: \t\tmax_message_bytes: 1024, timeout: 2.seconds(), tls: tls, compression: false
// expect-formatted: \t)
// expect-formatted: \tsocket := web_socket(
// expect-formatted: \t\turl: f"ws://{server.address()}/ws", headers: headers(), subprotocols: ["echo"],
// expect-formatted: \t\toptions: websocket_options
// expect-formatted: \t)?
// expect-formatted: \texpect_equal(socket.subprotocol(), "echo")?
// expect-formatted:
// expect-formatted: \t_sent := socket.send(data: "echo me")?
// expect-formatted:
// expect-formatted: \tmatch socket.receive()? {
// expect-formatted: \t\tmessage => {
// expect-formatted: \t\t\texpect_true(message.text)?
// expect-formatted: \t\t\texpect_equal(message.data.decode_utf8(), "echo me")?
// expect-formatted: \t\t}
// expect-formatted: \t\tnull => {
// expect-formatted: \t\t\treturn fail(message: "Unexpected case")
// expect-formatted: \t\t}
// expect-formatted: \t}
// expect-formatted:
// expect-formatted: \tserver.close()?
// expect-formatted: }
// expect-formatted:
// expect-formatted: export fn main() Int {
// expect-formatted: \tmatch exercise() {
// expect-formatted: \t\tok(_) => {
// expect-formatted: \t\t\treturn 0
// expect-formatted: \t\t}
// expect-formatted: \t\terror(_) => {
// expect-formatted: \t\t\treturn 1
// expect-formatted: \t\t}
// expect-formatted: \t}
// expect-formatted: }
