// conform: tags=testing,tier-io
// conform: phase=test
import (
	Bytes from "@std/bytes.ms",
	PromiseOptions, promise from "@std/concurrency/promise.ms",
	panic from "@std/core.ms",
	HttpClientOptions,
	HttpExchange,
	HttpMethod,
	HttpServerOptions,
	headers from "@std/net/http.ms",
	RequestOptions,
	connect,
	http_client,
	request,
	serve,
	web_socket from "@std/net/net.ms",
	TlsOptions from "@std/net/tls.ms",
	WebSocketKind, WebSocketMessage, WebSocketOptions from "@std/net/websocket.ms",
	expect_equal, expect_false, expect_ok, expect_true, fail from "@std/test/test.ms",
	sleep from "@std/time.ms",

	recv, send, within from "./support/conn.ms",
	http_result, list_headers, text_headers from "./support/http.ms",
)

fn tls_options() TlsOptions {
	return TlsOptions(
		server_name: "",
		roots_pem: "",
		certificate_pem: "",
		private_key_pem: "",
		alpn: [],
		require_client_certificate: false,
	)
}

fn echo(var exchange HttpExchange) Void! {
	if exchange.path() == "/ws" {
		var socket = (
			http_result(
				exchange.upgrade(
					allowed_origins: [],
					subprotocols: ["echo"],
					max_message_bytes: 1024,
				)
			)?
		)
		message := (
			(http_result(socket.input.next())?)
			or panic("called get() on null")
		)
		_sent := (
			http_result(
				socket.output.write(
					WebSocketMessage(
						data: message.data.clone(),
						kind: message.kind,
					)
				)
			)?
		)
		void socket.close()
		return ok()
	}

	var chain_1 = Map[String, List[String]]()
	chain_1.add(key: "X-Test", value: ["manuscript"])

	headers := (list_headers(chain_1)?)
	_started := exchange.send_headers(status: 201, headers: headers)?
	_written := (http_result(exchange.write("hello"))?)
}

test "HTTP buffered and streaming clients call a Manuscript handler" {
	options := HttpServerOptions(
		max_requests: 4,
		timeout: 3.seconds(),
		grace: 0.seconds(),
		tls: null,
	)
	server := (
		expect_ok(
			serve(address: "127.0.0.1:0", handler: echo, options: options)
		)?
	)
	url := f"http://{server.address()}/"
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
	expect_false(
		(
			response.metadata().status != 201
			or response.body != "hello".to_bytes()
		)
	)?
	expect_equal(response.metadata().headers.get_all("X-Test"), ["manuscript"])?

	client_options := HttpClientOptions(
		decompress: true,
		cookies: true,
		tls: tls_options(),
	)
	var client = expect_ok(http_client(client_options))?
	var body = (
		expect_ok(
			client.request(
				method: HttpMethod.Get,
				url: url,
				headers: (text_headers(Map[String, String]())?),
				body: "",
				max_response_bytes: 5,
				timeout: 2.seconds(),
			)
		)?
	)
	expect_equal(body.metadata.status, 201)?
	(
		expect_equal(
			(expect_ok(body.body.next())?) or panic("called get() on null"),
			"hello".to_bytes(),
		)?
	)
	expect_true((expect_ok(body.body.next())?) == null)?
	client.close()?

	_limited Void! := error(Error("HTTP: limit exceeded", kind: "EOVERFLOW"))

	match request(
		method: HttpMethod.Get,
		url: url,
		options: RequestOptions(
			headers: (text_headers(Map[String, String]())?),
			max_bytes: 4,
			timeout: 2.seconds(),
		),
	) {
		ok(_) => return fail("HTTP output budget ignored")
		error(cause) => {
			expect_equal(cause, Error("network: limit exceeded", kind: "EOVERFLOW"))?
		}
	}
}

test "WebSocket negotiates a protocol and echoes a text frame" {
	options := HttpServerOptions(timeout: 3.seconds(), grace: 0.seconds(), tls: null)
	server := (
		expect_ok(
			serve(address: "127.0.0.1:0", handler: echo, options: options)
		)?
	)
	client_options := WebSocketOptions(
		headers: (text_headers(Map[String, String]())?),
		subprotocols: ["echo"],
		max_message_bytes: 1024,
		timeout: 2.seconds(),
		tls: tls_options(),
		compression: false,
	)
	var socket = (
		expect_ok(
			web_socket(
				url: f"ws://{server.address()}/ws",
				options: client_options,
			)
		)?
	)
	expect_equal(socket.subprotocol, "echo")?

	_sent := (
		expect_ok(
			socket.output.write(
				WebSocketMessage(
					data: "é🙂".to_bytes(),
					kind: WebSocketKind.Text,
				)
			)
		)?
	)
	message := ((expect_ok(socket.input.next())?) or panic("called get() on null"))
	(
		expect_false(
			message.kind != WebSocketKind.Text or message.data != "é🙂".to_bytes()
		)?
	)
}

fn upgrade_status(address, version, extra String) String! {
	var client = connect(address, timeout: 2.seconds()).wait()?
	key := "dGhlIHNhbXBsZSBub25jZQ=="
	request := (
		f"GET /ws {version}\r\nHost: x\r\nUpgrade: websocket\r\nConnection: Upgrade\r\n"
		+ f"Sec-WebSocket-Version: 13\r\nSec-WebSocket-Key: {key}\r\n{extra}\r\n"
	)
	send(client, request)?

	reply := (recv(client, 2.seconds())?) or Bytes([])
	return ok((reply.decode_utf8() or "").split("\r\n").first().clone() or "")
}

test "WebSocket client options bound messages and reject bad values" {
	options := HttpServerOptions(timeout: 3.seconds(), grace: 0.seconds(), tls: null)
	server := (
		expect_ok(
			serve(address: "127.0.0.1:0", handler: echo, options: options)
		)?
	)
	url := f"ws://{server.address()}/ws"
	var limited = expect_ok(web_socket(url, WebSocketOptions(max_message_bytes: 10)))?
	over := limited.output.write(
		WebSocketMessage(
			data: "x".repeat(11).to_bytes(),
			kind: WebSocketKind.Binary,
		)
	)
	expect_equal(over.err().kind, "EOVERFLOW")?

	exact := WebSocketMessage(
		data: "y".repeat(10).to_bytes(),
		kind: WebSocketKind.Binary,
	)
	expect_ok(limited.output.write(exact))?

	echoed := ((expect_ok(limited.input.next())?) or panic("called get() on null"))
	expect_equal(echoed.data.length(), 10)?
	void limited.close()

	zero := web_socket(url, WebSocketOptions(max_message_bytes: 0))
	expect_equal(zero.err().kind, "EINVAL")?

	negative := web_socket(
		url,
		WebSocketOptions(timeout: 0.seconds().subtract(1.seconds())),
	)
	expect_equal(negative.err().kind, "EINVAL")?
}

test "WebSocket upgrades need HTTP/1.1 and one key" {
	options := HttpServerOptions(timeout: 3.seconds(), grace: 0.seconds(), tls: null)
	server := (
		expect_ok(
			serve(address: "127.0.0.1:0", handler: echo, options: options)
		)?
	)
	address := server.address()
	expect_equal(
		upgrade_status(address, "HTTP/1.1", "")?,
		"HTTP/1.1 101 Switching Protocols",
	)?
	expect_equal(upgrade_status(address, "HTTP/1.0", "")?, "HTTP/1.1 400 Bad Request")?
	expect_equal(
		upgrade_status(
			address,
			"HTTP/1.1",
			"Sec-WebSocket-Key: dGhlIHNhbXBsZSBub25jZQ==\r\n",
		)?,
		"HTTP/1.1 400 Bad Request",
	)?
}

fn report_host(var exchange HttpExchange) Void! {
	hosts := exchange.headers().get_all("Host")
	_started := exchange.send_headers(status: 200, headers: headers())?
	_written := (http_result(exchange.write(hosts.join(",")))?)
}

test "HTTP streaming handlers see the Host request header" {
	options := HttpServerOptions(
		max_requests: 2,
		timeout: 3.seconds(),
		grace: 0.seconds(),
		tls: null,
	)
	server := (
		expect_ok(
			serve(
				address: "127.0.0.1:0",
				handler: report_host,
				options: options,
			)
		)?
	)
	response := (
		expect_ok(
			request(
				method: HttpMethod.Get,
				url: f"http://{server.address()}/",
				options: RequestOptions(
					headers: (text_headers(Map[String, String]())?),
					timeout: 2.seconds(),
				),
			)
		)?
	)
	expect_equal(response.body, server.address().to_bytes())?
}

test "HTTP requests reject an empty method" {
	match request(
		method: HttpMethod.Custom(value: ""),
		url: "http://127.0.0.1:1/",
		options: RequestOptions(
			headers: (text_headers(Map[String, String]())?),
			timeout: 1.seconds(),
		),
	) {
		ok(_) => return fail("empty method accepted")
		error(cause) => {
			expect_equal(cause, Error("network: invalid input", kind: "EINVAL"))?
		}
	}
}

// The tests serve with `grace: 0.seconds()`, so dropping the server cancels this sleep
// instead of waiting it out.
fn silent(var exchange HttpExchange) Void! {
	var _socket = (
		http_result(
			exchange.upgrade(
				allowed_origins: [],
				subprotocols: [],
				max_message_bytes: null,
			)
		)?
	)
	void sleep(30.seconds()).wait()
}

test "a WebSocket read cancelled by its timeout leaves the socket closable" {
	server := (
		expect_ok(
			serve(
				address: "127.0.0.1:0",
				handler: silent,
				options: HttpServerOptions(grace: 0.seconds()),
			)
		)?
	)
	var socket = expect_ok(web_socket(f"ws://{server.address()}/"))?
	expect_true(within(socket.input, 50.milliseconds()).is_error())?
	expect_ok(socket.close())?
}

test "a promise cancelled while it owns a WebSocket closes it without ending the program" {
	server := (
		expect_ok(
			serve(
				address: "127.0.0.1:0",
				handler: silent,
				options: HttpServerOptions(grace: 0.seconds()),
			)
		)?
	)
	var socket = expect_ok(web_socket(f"ws://{server.address()}/"))?

	// The closure takes the socket; its close at the end of the cancelled task parks,
	// which a cancel still pending on that task used to turn into a process exit.
	read := promise(() => socket.input.next()).with(
		options: PromiseOptions(timeout: 50.milliseconds())
	).wait()
	expect_true(read.is_error())?
}

fn direct(var exchange HttpExchange) Void! {
	var socket = http_result(
		exchange.upgrade(
			allowed_origins: [],
			subprotocols: [],
			max_message_bytes: null,
		)
	)?
	message := ((http_result(socket.input.next())?) or panic("called get() on null"))
	_sent := http_result(socket.output.write(message.clone()))?
}

test "HttpExchange.upgrade returns a WebSocket" {
	server := expect_ok(serve(address: "127.0.0.1:0", handler: direct))?
	var socket = expect_ok(web_socket(f"ws://{server.address()}/"))?
	_sent := (
		expect_ok(
			socket.output.write(
				WebSocketMessage(
					data: "hi".to_bytes(),
					kind: WebSocketKind.Text,
				)
			)
		)?
	)
	message := ((expect_ok(socket.input.next())?) or panic("called get() on null"))
	expect_equal(message.data, "hi".to_bytes())?
}
// expect-exit: 0
// expect-tests: passed=9 failed=0
