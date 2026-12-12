// ms: allow_effect ffi
// ms: allow_effect std.clock.read

import (
	Bytes, join from "@std/bytes.ms",
	Promise, PromiseOptions, set_options from "@std/concurrency/promise.ms",
	Data, Writable from "@std/core.ms",
	JsonOptions, parse, stringify from "@std/data/json.ms",
	ReadStream from "@std/io/io.ms",
	read_all from "@std/io/streams.ms",
	TlsOptions from "@std/net/tls.ms",
	WebSocket from "@std/net/websocket.ms",
	Duration from "@std/time.ms",

	msstd_http_client_close from "@std/internal/abi/net.ms",
	CurlRequest, http_client_send from "@std/internal/http/client.ms",
	CurlBody, CurlBodyReader, curl_body_reader from "@std/internal/http/client_body.ms",
	header_ascii_lower_text, header_valid_name from "@std/internal/http/headers.ms",
	NativeHttpClient from "@std/internal/http/http.ms",
	serve_exchange_close,
	serve_exchange_headers,
	serve_exchange_method,
	serve_exchange_path,
	serve_exchange_protocol,
	serve_exchange_query,
	serve_exchange_read,
	serve_exchange_send,
	serve_exchange_send_headers,
	serve_exchange_write_bytes from "@std/internal/http/serve_ex.ms",
	within from "@std/internal/runtime/count.ms",
	invalid_input, limit_exceeded from "@std/internal/runtime/errors.ms",
	WsUpgradeOptions, ws_server_upgrade from "@std/internal/ws/open.ms",
	web_socket_from from "@std/internal/ws/stream.ms",
	WsExchangeRef,
	ws_guard_close_now,
	ws_guard_new,
	ws_guard_ptr from "@std/internal/ws/ws.ms",
)

// A header name as first spelled, with its values in append order. A map keyed by the
// lowercase name holds one per name.
type HeaderField {
	name String
	values List[Bytes]
}

/*
Mutable HTTP header fields. Names are ASCII case-insensitive, and each name holds separate values: Strings by default,
Bytes on request. Names keep their first-insertion order and spelling; values keep append order.
Headers have one owner: assignment moves them, mutation needs `var`, and `clone()` copies them.
*/
export opaque type HttpHeaders {
	fields Map[String, HeaderField]
}

// Appends a value, text or raw bytes, under a valid HTTP name; an invalid name returns
// EINVAL. Requests and responses validate field values and framing again when they
// are sent.
fn var HttpHeaders.append[T Writable](name &String, value &T) Void! {
	if not header_valid_name(name.view_bytes()) { return error(invalid_input()) }

	key := header_ascii_lower_text(name)
	bytes := value.view_bytes().clone()

	if self.fields.contains(key) {
		self.fields[key].values.append(bytes)
	} else {
		self.fields.add(key, HeaderField(name: name.clone(), values: [bytes]))
	}
}

// Returns the first value as text, or null for an absent name. A value that is not
// valid UTF-8 is skipped; read it with get_all_bytes.
fn HttpHeaders.get(name &String) String? {
	found := self.fields.get(header_ascii_lower_text(name))
	if found == null { return null }

	for value in found.values {
		text := value.decode_utf8()
		if text != null { return text }
	}

	return null
}

// Returns every value as an owned list, empty for an absent name.
// A received value that is not valid UTF-8 is left out; read it with get_all_bytes.
fn HttpHeaders.get_all(name &String) List[String] {
	var out List[String] = []
	found := self.fields.get(header_ascii_lower_text(name))
	if found == null { return out }

	for value in found.values {
		text := value.decode_utf8()
		if text != null { out.append(text) }
	}

	return out
}

// Returns the raw bytes of every value as an owned list, or null for an absent
// name.
fn HttpHeaders.get_all_bytes(name &String) List[Bytes]? {
	found := self.fields.get(header_ascii_lower_text(name))
	if found == null { return null }

	return found.values.clone()
}

// Reports whether the name has any value, whatever its encoding.
fn HttpHeaders.contains(name &String) Bool {
	return self.fields.contains(header_ascii_lower_text(name))
}

// Returns the names in insertion order, each as spelled when first inserted.
fn HttpHeaders.names() List[String] {
	return self.fields.values().map(field => field.name.clone())
}

// Removes a name and its values; an absent name changes nothing. Previously returned
// value lists remain unchanged.
fn var HttpHeaders.remove(name &String) Void {
	self.fields.remove(header_ascii_lower_text(name))
}

// Copies every name and value into independent headers.
fn HttpHeaders.clone() HttpHeaders {
	return HttpHeaders(fields: self.fields.clone())
}

// Creates empty mutable headers. No header values are joined or comma-combined.
export fn headers() HttpHeaders {
	return HttpHeaders(fields: Map[String, HeaderField]())
}

// Response status and headers shared by buffered and streaming response access.
export type HttpResponseMetadata {
	// The received status; editing metadata leaves wire/body behavior unchanged.
	status Int
	// The header fields, with every repeated value retained.
	headers HttpHeaders
	// The protocol the response used, such as `HTTP/1.1` or `HTTP/2.0`; empty when the
	// source does not report one.
	protocol String = ""
}

// A buffered response. Error statuses are ordinary responses; use `check_status` to
// reject them.
export type ClientResponse {
	// Response metadata; changing it requires a mutable response and no live borrow of
	// head.
	head HttpResponseMetadata
	// The complete response payload within the supplied byte bound.
	body Bytes
}

// Returns an independent copy of the response metadata, including its headers.
fn ClientResponse.metadata() HttpResponseMetadata {
	return self.head.clone()
}

// Returns whether the status is 200 through 299.
fn ClientResponse.ok() Bool {
	return self.head.status >= 200 and self.head.status < 300
}

// Decodes the body as UTF-8.
fn ClientResponse.text() String! {
	text := self.body.decode_utf8()
	if text != null { return ok(text) }

	return error(Error("fetch: body is not valid UTF-8", kind: "EBADMSG"))
}

// Decodes the body as JSON into `T`, as in `response.json[User]()?`; use
// `JsonValue` for untyped data.
fn ClientResponse.json[T Data](ignore_unknown_fields Bool = true) T! {
	text := self.text()?
	return parse[T](text, JsonOptions(ignore_unknown_fields: ignore_unknown_fields))
}

// Succeeds when the status is 200 through 299. Otherwise returns an `Error` of kind
// `EIO` whose `details` hold the status, so `response.check_status()?` rejects error
// responses.
fn ClientResponse.check_status() Void! {
	if self.ok() { return ok() }
	return error(Error(
		f"fetch: unexpected status {self.head.status}", kind: "EIO",
		details: {"status": self.head.status.to_string()}
	))
}

// The token of the safe and common methods, or an empty string for the rest.
fn common_token(method &HttpMethod) String {
	match method {
		Get => return "GET"
		Head => return "HEAD"
		Post => return "POST"
		Put => return "PUT"
		Patch => return "PATCH"
		_ => return ""
	}
}

// Known HTTP methods, plus extension tokens validated by outgoing operations.
export enum HttpMethod {
	// Requests the selected representation.
	Get
	// Requests response metadata without a body.
	Head
	// Submits a representation for processing.
	Post
	// Replaces the selected representation.
	Put
	// Applies a partial modification.
	Patch
	// Removes the selected representation.
	Delete
	// Establishes a tunnel to the request target.
	Connect
	// Asks which communication options the target supports, without transferring a
	// body.
	Options
	// Requests a diagnostic loopback.
	Trace
	// Carries an extension token; requests reject empty or malformed tokens.
	Custom(
		// The method token; it must be a non-empty HTTP token such as PURGE.
		value String
	)
}

// Returns the method token; outgoing requests reject malformed Custom tokens.
fn HttpMethod.to_string() String {
	match self {
		Delete => return "DELETE"
		Connect => return "CONNECT"
		Options => return "OPTIONS"
		Trace => return "TRACE"
		Custom(value) => return value.clone()
		_ => return common_token(self)
	}
}

// Reusable HTTP client with connection pooling and explicit response limits.
// Outbound headers retain separate values in their stored order.
export type HttpClient {
	// The runtime handle; it is released by `close` and owned by this value.
	native NativeHttpClient
}

// Cancels in-flight requests, closes open response bodies, and drops idle pooled
// connections. Safe to call repeatedly; later requests return EBADF.
fn move HttpClient.close() Void! {
	msstd_http_client_close(self.native)
}

// Sends the request, with `body` as text or `Bytes`, and returns the response with its
// body as a stream. `options.max_bytes` bounds the body (null sets no limit) and
// `options.timeout` bounds the whole exchange (null waits without limit).
fn HttpClient.request(
	method &HttpMethod, url &String, body &Writable = "",
	options &RequestOptions = RequestOptions()
) StreamingResponse! {
	raw := self.request_raw(method, url, body.view_bytes(), options)?
	return ok(response(raw))
}

// Sends `body` as `Bytes` and returns the native response, for callers that buffer the
// whole response body with `RawResponse.read_all`.
fn HttpClient.request_raw(
	method &HttpMethod, url &String, body &Bytes,
	options &RequestOptions = RequestOptions()
) RawResponse! {
	request := CurlRequest(
		method: method.to_string(), max_response_bytes: options.max_bytes,
		timeout: options.timeout.clone()
	)
	got := http_client_send(self.native, url, request, options.headers, body)?
	return ok(RawResponse(native: got))
}

// Reads `body` to its end, then sends it as the request body. The upload is buffered,
// not streamed, so the whole body must fit in memory.
fn HttpClient.request_stream(
	method &HttpMethod, url &String, body ReadStream[Bytes],
	options &RequestOptions = RequestOptions()
) StreamingResponse! {
	data := read_all(body, null)?
	return self.request(method, url, data, options)
}

/*
Per-call settings of a request, from `HttpClient.request` or `@std/net/net.ms` `request`: the headers to send, a bound on the response body, and a time budget.
*/
export type RequestOptions {
	// The header fields to send with the request; empty by default. Transport headers
	// such as `Host` and `Content-Length` are set by the request itself.
	headers HttpHeaders = headers()
	// Largest accepted response body in bytes. A longer body returns EOVERFLOW; null
	// sets no limit.
	max_bytes UInt? = null
	// Time budget for the whole request; ETIMEDOUT when it elapses. null waits
	// indefinitely.
	timeout Duration? = null
}

// Connection, redirect, cookie, decompression, and TLS settings for an HTTP client.
export type HttpClientOptions {
	// Most redirects followed per request. 0 returns the redirect response itself, null
	// sets no cap, and a negative count is rejected. Redirects that downgrade from
	// HTTPS, leave the network's restrictions, or carry user info are refused.
	max_redirects UInt?
	// Number of idle connections kept for reuse. Must be nonnegative; null sets no
	// explicit cap.
	max_idle_connections UInt?
	// Largest accepted size of a response header block, in bytes. Must be positive;
	// null uses the default of 1 MiB.
	max_header_bytes UInt?
	// How long an idle pooled connection is kept before it is closed. null never
	// expires it, and a negative duration is rejected.
	idle_timeout Duration?
	// When True, gzip-encoded responses are decoded transparently, with
	// `max_response_bytes` bounding the decoded size; when False (the default), bodies
	// arrive exactly as sent.
	decompress Bool = false
	// When True, the client keeps an in-memory cookie jar for its lifetime, respecting
	// public-suffix boundaries; when False (the default), no cookies are stored or sent
	// automatically.
	cookies Bool = false
	// TLS trust and client-certificate settings for `https` requests. The host name is
	// taken from each URL, so `server_name` is ignored.
	tls TlsOptions = TlsOptions(
		server_name: "", roots_pem: "", certificate_pem: "", private_key_pem: "",
		alpn: [], require_client_certificate: false
	)
}

// One streaming server exchange. Read or write incrementally and close when done.
// Received headers are an owned copy; repeated values stay separate.
export interface HttpExchange {
	// Ends the exchange, interrupting reads or writes in progress. Later operations
	// return EBADF.
	var fn close() Void
	// Returns an owned copy of the request headers with every repeated value retained.
	fn headers() HttpHeaders
	// Returns the request method, using the Custom case for extension tokens.
	fn method() HttpMethod
	// Returns an opaque handle that lets `buffered` read the headers of a served
	// request on demand; 0 for any exchange whose `headers()` must be called instead.
	fn served_handle() Int
	// Returns the percent-decoded request path with dot segments resolved.
	// Requests with an encoded slash or NUL are rejected before the handler runs.
	fn path() String
	// Returns the protocol the request arrived over, such as `HTTP/1.1` or `HTTP/2.0`.
	fn protocol() String
	// Returns the raw query string without the leading `?`; it is empty when there is
	// null.
	fn query() String
	// Returns the next chunk of the request body, at most `max_bytes` and never more
	// than 65536, or null at the end of the body. Reading past `max_body_bytes` returns
	// an `Error` of kind `EOVERFLOW`, and a non-positive `max_bytes` returns EINVAL.
	var fn read(max_bytes UInt?) Bytes?!
	// Reads the whole request body once and returns it borrowed from the exchange, so
	// it stays valid as long as the exchange does and later calls return the same
	// bytes. A body over `max_body_bytes` returns `EOVERFLOW`, and `limit` also bounds
	// it when given. A body that arrives in one chunk is not copied. Use `read` instead
	// to stream a body piece by piece.
	var fn body(limit UInt?) &Bytes!
	// Sends a whole response: the status line, `headers`, and `body` with its length
	// known, so the response carries `Content-Length` rather than chunked framing.
	// Requests with HEAD and statuses without a body get the head alone. The rules of
	// `send_headers` apply, `body` is bounded by `max_response_bytes`, and nothing else
	// may be sent afterwards.
	var fn send(status Int, headers &HttpHeaders, body &Bytes) Void!
	// Sends the status line and headers once, before any body is written. The status
	// must be 200 through 599, header names cannot be `Content-Length`,
	// `Transfer-Encoding`, or `Connection`, and header bytes are bounded by
	// `max_header_bytes`. A second call returns EINVAL and a closed exchange returns
	// EBADF.
	var fn send_headers(status Int, headers &HttpHeaders) Void!
	// Switches the connection to a WebSocket after checking the `Origin` header.
	// Requests without an Origin are accepted. Otherwise the Origin must exactly match
	// an entry of `allowed_origins` or, when that list is empty, the request's own
	// scheme and host.
	// `subprotocols` lists the protocols the server accepts, and `max_message_bytes`
	// must be positive when given. An exchange that already sent headers or upgraded
	// returns EINVAL, and a request that is not a valid WebSocket upgrade returns EIO.
	var fn upgrade(
		allowed_origins, subprotocols &List[String] = [], max_message_bytes UInt? = null
	) WebSocket!
	// Writes one chunk of the response body and flushes it.
	// `send_headers` must come first, and writing beyond `max_response_bytes` returns an
	// `Error` of kind `EOVERFLOW`. A write on a HEAD request succeeds and drops the
	// bytes, so a handler written for GET needs no HEAD case. Statuses 204 and 304
	// cannot have a body, so a write returns EINVAL.
	var fn write(data &Writable) Void!
}

// An `HttpExchange` over the Manuscript server exchange box.
type ServerExchange {
	addr Int
	ws_ref WsExchangeRef
	held Bytes
	has_held Bool
}

fn var hold ServerExchange.body(limit UInt?) &Bytes! {
	if not self.has_held {
		self.held = read_body(
			ServerExchange(
				addr: self.addr, ws_ref: WsExchangeRef(exchange_addr: self.addr),
				held: Bytes(), has_held: false
			),
			limit,
		)?
		self.has_held = true
	}

	return ok(self.held)
}

fn var ServerExchange.close() Void {
	ws_guard_close_now(self.ws_ref, self.addr)
	serve_exchange_close(self.addr)
}

fn ServerExchange.headers() HttpHeaders {
	return serve_exchange_headers(self.addr)
}

fn ServerExchange.served_handle() Int {
	return self.addr
}

fn ServerExchange.method() HttpMethod {
	return method_of(serve_exchange_method(self.addr))
}

fn ServerExchange.path() String {
	return serve_exchange_path(self.addr)
}

fn ServerExchange.protocol() String {
	return serve_exchange_protocol(self.addr)
}

fn ServerExchange.query() String {
	return serve_exchange_query(self.addr)
}

fn var ServerExchange.read(max_bytes UInt?) Bytes?! {
	return serve_exchange_read(self.addr, max_bytes)
}

fn var ServerExchange.send(status Int, headers &HttpHeaders, body &Bytes) Void! {
	return serve_exchange_send(self.addr, status, headers, body)
}

fn var ServerExchange.send_headers(status Int, headers &HttpHeaders) Void! {
	return serve_exchange_send_headers(self.addr, status, headers)
}

fn var ServerExchange.upgrade(
	allowed_origins, subprotocols &List[String], max_message_bytes UInt?
) WebSocket! {
	options := WsUpgradeOptions(
		headers: self.headers(), allowed_origins: allowed_origins.clone(),
		subprotocols: subprotocols.clone(), max_message_bytes: max_message_bytes
	)
	native := ws_server_upgrade(self.addr, self.ws_ref, options)?
	return ok(web_socket_from(native))
}

fn var ServerExchange.write(data &Writable) Void! {
	return serve_exchange_write_bytes(self.addr, data.view_bytes())
}

// The `HttpMethod` a request line names; a token that is not one of the nine standard
// methods is `Custom`.
fn method_of(text String) HttpMethod {
	if text == "GET" { return HttpMethod.Get }
	if text == "HEAD" { return HttpMethod.Head }
	if text == "POST" { return HttpMethod.Post }
	if text == "PUT" { return HttpMethod.Put }
	if text == "PATCH" { return HttpMethod.Patch }
	if text == "DELETE" { return HttpMethod.Delete }
	if text == "CONNECT" { return HttpMethod.Connect }
	if text == "OPTIONS" { return HttpMethod.Options }
	if text == "TRACE" { return HttpMethod.Trace }

	return HttpMethod.Custom(value: text)
}

// The closure the runtime calls for each request: it presents the exchange as an
// `HttpExchange` to the program's handler and answers 1 when the handler failed, 0
// otherwise. The runtime reads only that flag, so the handler's result (and the `Error`
// it may hold) is released here, by this function's own scope.
export fn native_handler(move handler fn(var &HttpExchange) Void!) fn(Int) Int {
	return fn(exchange_addr Int) {
		guard := ws_guard_new(exchange_addr)
		result := handler(ServerExchange(
			addr: exchange_addr, ws_ref: ws_guard_ptr(guard), held: Bytes(),
			has_held: false
		))
		if result.is_error() { return 1 }

		return 0
	}
}

// Buffered request accepted by the simple HTTP server handler.
export type HttpRequest {
	// The request method, using the Custom case for extension tokens.
	method HttpMethod
	// The percent-decoded request path with dot segments resolved, so `/a/../b` arrives
	// as `/b`.
	path String
	// The raw query string without the leading `?`; empty when there is null.
	query String
	// The complete request body, at most `max_body_bytes` long.
	body Bytes
	// The request headers, for a request built by hand. A served request leaves them
	// empty and `headers()` reads them from the connection.
	fields HttpHeaders = headers()
	// The protocol the request arrived over, such as `HTTP/1.1` or `HTTP/2.0`; empty
	// when not reported.
	protocol String = ""
	// Reads the headers of a served request when `headers()` asks; null for one built
	// by hand.
	load (fn() HttpHeaders)? = null
}

// Returns an owned copy of the request headers with every repeated value retained.
// A served request reads them from the connection on each call, so keep the result
// when it is used more than once.
fn HttpRequest.headers() HttpHeaders {
	load := self.load
	if load != null { return load() }

	return self.fields.clone()
}

// Buffered response returned by the simple HTTP server handler.
export type HttpResponse {
	// The HTTP status code, which must be 200 through 599; other values are answered
	// with a 500 error.
	status Int
	// The response body bytes, which must not exceed `max_response_bytes`; the server
	// sets the content length.
	body Bytes
	// The response headers to send, empty by default; `Content-Length`,
	// `Transfer-Encoding`, and `Connection` are rejected with a 500 error.
	headers HttpHeaders = headers()
}

// A running HTTP server. Close it, or drop it, to stop accepting and drain.
export type HttpServer {
	// The accept loop, which owns the connection promises. It is declared first so it
	// ends before what it uses.
	accepting Promise[Void]
	// The bound local address as `host:port`.
	bound String
	// Whether `close` has been called, so `wait` reports a normal stop.
	stopped Bool
}

// Stops accepting and asks every connection to finish: idle ones close at once,
// requests in flight finish within `grace`, then the rest are cancelled. It returns
// once the server has stopped, and consumes the server.
fn move HttpServer.close() Void! {
	self.stopped = true
	self.accepting.cancel()
}

// Returns the bound local address as `host:port` text, which reveals the port
// chosen when listening on port 0.
fn hold HttpServer.address() &String {
	return self.bound
}

// Waits until the server has stopped. Returns Ok after `close`, or the error that
// ended accepting (`EIO` with the host's text). `timeout` bounds the wait, and the
// server is cancelled when it passes.
fn HttpServer.wait(timeout &Duration? = null) Void! {
	set_options(self.accepting, PromiseOptions(timeout: timeout.clone()))

	ended := self.accepting.wait()
	if self.stopped { return ok() }

	return ended
}

// Request and response limits, deadlines, graceful shutdown, and TLS server settings.
export type HttpServerOptions {
	// Most requests handled at once; further requests are answered with 503. Must be
	// positive; null sets no cap.
	max_requests UInt?
	// Largest accepted request body, in bytes. Must be nonnegative; null sets no cap.
	max_body_bytes UInt?
	// Most response body bytes a handler may write, in bytes. Must be nonnegative; null
	// sets no cap.
	max_response_bytes UInt?
	// Largest accepted request header block and largest response header block, in
	// bytes. Must be positive; null uses the default of 1 MiB.
	max_header_bytes UInt?
	// Per-request time budget covering reading the request, running the handler, and
	// writing the response; an idle plain-HTTP connection waiting for its next request
	// is also closed after it. A handler still running at the deadline is cancelled
	// (its waits end and resource cleanup runs) and the request is answered 504; a
	// WebSocket it opened is not limited. Must be positive; null sets no deadline.
	timeout Duration?
	// How long `close` waits for in-flight requests to finish before cancelling them.
	// null waits without limit and 0 cancels immediately.
	grace Duration?
	// Some(options) serves HTTPS and negotiates HTTP/2 or HTTP/1.1 through ALPN; null,
	// the default, serves plain HTTP/1.1.
	tls TlsOptions?
}

// The native response a client operation returns: its body is read through
// `StreamingResponse.body`. Metadata remains available after close; each metadata()
// call returns an independent copy.
export opaque type RawResponse {
	// The runtime handle; it is released by `close` and owned by this value.
	native CurlBody
}

// Cancels the rest of the response and releases its connection. Safe to call
// repeatedly; reads afterwards return EBADF. A fully read body lets the connection
// be reused.
fn move RawResponse.close() Void! {
	return self.native.close()
}

// Returns an independent copy of the response head (status and headers), including
// after close.
fn RawResponse.metadata() HttpResponseMetadata {
	return self.native.metadata()
}

// Reads the rest of the body into one value, bounded by the request's
// `max_response_bytes`. A plain HTTP/1.1 body of known length arrives straight into
// the result without intermediate copies.
fn RawResponse.read_all() Bytes! {
	return self.native.read_all()
}

// A client response: the head and the body as a stream. Closing or dropping the body
// cancels the rest of the response and releases its connection; a fully read body lets
// the connection be reused.
export type StreamingResponse {
	// Status and headers, available whether or not the body is read.
	metadata HttpResponseMetadata
	// The body, at most 64 KiB per item. Reading past the request's
	// `max_response_bytes` returns an `Error` of kind `EOVERFLOW`.
	body ReadStream[Bytes]
}

// Closes the body, which cancels what is unread and releases the connection.
fn move StreamingResponse.close() Void! {
	return self.body.close()
}

type ResponseSource {
	reader CurlBodyReader
}

fn var ResponseSource.next() Bytes?! {
	return self.reader.next_chunk()
}

fn move ResponseSource.close() Void! {
	return self.reader.close()
}

fn response(raw RawResponse) StreamingResponse {
	metadata := raw.metadata()
	return StreamingResponse(
		metadata: metadata,
		body: ReadStream[Bytes](ResponseSource(reader: curl_body_reader(raw.native)))
	)
}

// Reads the rest of the request body into one value. A body over `max_body_bytes` of
// the server's options returns EOVERFLOW; `limit` also bounds it when given.
export fn read_body(var exchange &HttpExchange, limit UInt? = null) Bytes! {
	first := exchange.read()?
	head := first
	if head != null { return read_rest(exchange, head, limit) }

	return ok("".to_bytes())
}

// Joins `head` with the chunks after it. A body that fits one chunk is returned without
// copying.
fn read_rest(var exchange &HttpExchange, head Bytes, limit UInt?) Bytes! {
	var total = head.length()
	if not within(total, limit) {
		return error(limit_exceeded())
	}

	second := exchange.read()?
	next := second

	if next != null {
		total += next.length()
		if not within(total, limit) {
			return error(limit_exceeded())
		}

		return read_more(exchange, [head, next], total, limit)
	}

	return ok(head)
}

fn read_more(
	var exchange &HttpExchange, chunks List[Bytes], total UInt, limit UInt?
) Bytes! {
	var parts = chunks
	var size = total

	while true {
		chunk := exchange.read()?
		bytes := chunk

		if bytes != null {
			size += bytes.length()
			if not within(size, limit) {
				return error(limit_exceeded())
			}

			parts.append(bytes)
		} else {
			return ok(join(parts))
		}
	}
}

// Sends `response` whole: its status and headers, then its body.
export fn reply(var exchange &HttpExchange, response &HttpResponse) Void! {
	return exchange.send(response.status, response.headers, response.body)
}

// Builds a response with a UTF-8 text body and no headers.
export fn text(status Int, body &String) HttpResponse {
	return HttpResponse(status: status, body: body.to_bytes())
}

// Builds a response whose body is `value` encoded as JSON, with
// `Content-Type: application/json`. A value `stringify` cannot encode returns EIO with
// its diagnostic.
export fn json[T Data](status Int, value &T) HttpResponse! {
	body := stringify(value)
	if body.is_error() { return error(Error(body.err().message.clone(), kind: "EIO")) }

	var sent = headers()
	sent.append("Content-Type", "application/json")?
	return ok(HttpResponse(status: status, headers: sent, body: body.get().to_bytes()))
}

// Builds a redirect to `location` with an empty body. The status should be 301, 302,
// 303, 307, or 308; the default 303 sends a followed POST on as a GET.
export fn redirect(location &String, status Int = 303) HttpResponse! {
	var sent = headers()
	sent.append("Location", location)?
	return ok(HttpResponse(status: status, headers: sent, body: "".to_bytes()))
}

// Adapts a handler that maps a whole request to a whole response into an exchange
// handler for `serve`. The request body is read in full first.
//
// <!-- manuscript-example: {"mode":"fragment","given":[]} -->
// ```manuscript
// import buffered, text from "@std/net/http.ms"
// import serve from "@std/net/net.ms"
//
// handler := buffered(request => text(200, f"hello {request.path}"))
// server := serve("127.0.0.1:0", handler)?
// server.close()?
// ```
export fn buffered(
	move handler fn(&HttpRequest) HttpResponse
) fn(var &HttpExchange) Void! {
	return fn(var exchange &HttpExchange) => serve_buffered(handler, exchange)
}

fn serve_buffered(
	handler fn(&HttpRequest) HttpResponse,
	var exchange &HttpExchange
) Void! {
	body := read_body(exchange)?
	handle := exchange.served_handle()
	var request = HttpRequest(
		method: exchange.method(), path: exchange.path(), query: exchange.query(),
		body: body, protocol: exchange.protocol()
	)

	if handle == 0 {
		request.fields = exchange.headers()
	} else {
		request.load = () => serve_exchange_headers(handle)
	}

	return reply(exchange, handler(request))
}
