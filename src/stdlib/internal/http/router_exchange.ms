// ms: allow_effect std.clock.read

// The in-process exchanges and shared state behind `Router.call` and the middleware in
// router.ms: slots, the test exchange, and the tap that counts what an exchange sends.
import (
	Bytes, BytesBuilder from "@std/bytes.ms",
	Writable, panic from "@std/core.ms",
	HttpExchange,
	HttpHeaders,
	HttpMethod,
	HttpRequest,
	HttpResponse,
	headers,
	read_body from "@std/net/http.ms",
	WebSocket from "@std/net/websocket.ms",

	msrt_pipe_new,
	msrt_pipe_read,
	msrt_pipe_write,
	msrt_promise_drop,
	msrt_promise_take,
	msrt_promise_wait from "@std/internal/abi/runtime.ms",
	invalid_input, resource_closed from "@std/internal/runtime/errors.ms",
	pipe_close_reader, pipe_close_writer from "@std/internal/runtime/promises.ms",
)

// The value of a slot while one holder works on it; it returns to the slot when the
// scope ends, however it ends.
export type Held[T] {
	// The slot the item came from and returns to.
	slot Int
	// One item while held; moving it out through `pop` returns it to the slot.
	items List[T]
	// Whether the item is still out of the slot.
	held Bool
}

// Returns the item to its slot when it is still held.
fn move Held[T].close() Void! {
	if self.held {
		self.held = false

		value := self.items.pop()
		if value != null {
			put_slot(self.slot, value)
		}
	}
}

// What an in-process handler has sent so far.
export type TestState {
	// The status of the response; zero until it is sent.
	status Int
	// Whether the response headers went out.
	sent Bool
	// Whether the response is finished.
	complete Bool
	// Whether the handler closed the exchange.
	closed Bool
	// The headers the handler sent with the response, copied when it is collected.
	head HttpHeaders
	// The response body written so far.
	body BytesBuilder
	// The request body not yet read, or null before the first read.
	unread Bytes?
}

type TestExchange {
	request HttpRequest
	state Int
	held Bytes
	has_held Bool
}

fn var hold TestExchange.body(limit UInt?) &Bytes! {
	if not self.has_held {
		self.held = read_body(
			TestExchange(
				request: self.request.clone(), state: self.state, held: Bytes(),
				has_held: false
			),
			limit,
		)?
		self.has_held = true
	}

	return ok(self.held)
}

fn var TestExchange.close() Void {
	var guard = hold[TestState](self.state)
	guard.items[0].closed = true
}

fn TestExchange.headers() HttpHeaders {
	return self.request.headers()
}

fn TestExchange.served_handle() Int {
	return 0
}

fn TestExchange.method() HttpMethod {
	return self.request.method.clone()
}

fn TestExchange.path() String {
	return self.request.path.clone()
}

fn TestExchange.protocol() String {
	return self.request.protocol.clone()
}

fn TestExchange.query() String {
	return self.request.query.clone()
}

fn var TestExchange.read(max_bytes UInt?) Bytes?! {
	requested := max_bytes or 65536
	if requested == 0 { return error(invalid_input()) }

	var max = requested
	if max > 65536 { max = 65536 }

	var guard = hold[TestState](self.state)
	if guard.items[0].closed {
		return error(resource_closed())
	}

	chunk := guard.items[0].unread.clone()
	guard.items[0].unread = null

	bytes := chunk

	if bytes != null {
		if bytes.length() == 0 { return ok(null) }

		var n = bytes.length()
		if max < n { n = max }
		if n < bytes.length() {
			guard.items[0].unread = bytes.slice(n, bytes.length()).get()
		}
		return ok(bytes.slice(0, n).get())
	}

	return ok(null)
}

fn var TestExchange.send_headers(status Int, headers &HttpHeaders) Void! {
	if status < 200 or status > 599 {
		return error(invalid_input())
	}
	if headers.contains("Content-Length") {
		return error(invalid_input())
	}
	if headers.contains("Transfer-Encoding") {
		return error(invalid_input())
	}
	if headers.contains("Connection") {
		return error(invalid_input())
	}

	var guard = hold[TestState](self.state)
	if guard.items[0].closed {
		return error(resource_closed())
	}
	if guard.items[0].sent { return error(invalid_input()) }

	guard.items[0].status = status
	guard.items[0].head = headers.clone()
	guard.items[0].sent = true
}

fn var TestExchange.send(status Int, headers &HttpHeaders, body &Bytes) Void! {
	self.send_headers(status, headers)?

	var guard = hold[TestState](self.state)
	guard.items[0].complete = true
	if self.request.method.to_string() == "HEAD" or not has_body(status) { return ok() }

	guard.items[0].body.append_bytes(body)
}

fn var TestExchange.upgrade(
	allowed_origins, subprotocols &List[String], max_message_bytes UInt?
) WebSocket! {
	return error(Error("router: WebSocket upgrades need a server", kind: "ENOTSUP"))
}

fn var TestExchange.write(data &Writable) Void! {
	var guard = hold[TestState](self.state)
	if guard.items[0].closed {
		return error(resource_closed())
	}
	if not guard.items[0].sent or guard.items[0].complete {
		return error(invalid_input())
	}
	if not has_body(guard.items[0].status) {
		return error(invalid_input())
	}
	if self.request.method.to_string() == "HEAD" { return ok() }

	guard.items[0].body.append_bytes(data.view_bytes())
}

// The response a test exchange collected: 204 with no body when the handler sent
// nothing.
export fn finished(state Int) HttpResponse! {
	var guard = hold[TestState](state)
	if not guard.items[0].sent {
		return ok(HttpResponse(status: 204, headers: headers(), body: "".to_bytes()))
	}

	return ok(HttpResponse(
		status: guard.items[0].status, headers: guard.items[0].head.clone(),
		body: guard.items[0].body.drain()
	))
}

// Whether a response with this status may carry a body.
fn has_body(status Int) Bool {
	return status >= 200 and status != 204 and status != 304
}

// What a wrapped exchange has sent so far.
export type TapState {
	// The status the response went out with; zero before it is sent.
	status Int
	// The body bytes sent so far.
	bytes UInt
}

// An exchange that passes everything to `inner`, adds `extra` to the headers of its
// response, and counts the status and body bytes sent.
type Tap {
	inner HttpExchange
	extra, request HttpHeaders
	state Int?
}

// The body bytes the exchange transmits: null for HEAD or a status that forbids a
// body.
fn Tap.sent_length(status Int, length UInt) UInt {
	if self.inner.method() == HttpMethod.Head or not has_body(status) { return 0 }
	return length
}

// The status the response headers went out with, or 200 before any are sent.
fn Tap.status_so_far() Int {
	state := self.state

	if state != null {
		seen := snapshot(state).status
		if seen != 0 { return seen }
	}

	return 200
}

fn var Tap.close() Void {
	self.inner.close()
}

fn Tap.headers() HttpHeaders {
	return self.request.clone()
}

fn Tap.served_handle() Int {
	return 0
}

fn Tap.method() HttpMethod {
	return self.inner.method()
}

fn Tap.path() String {
	return self.inner.path()
}

fn Tap.protocol() String {
	return self.inner.protocol()
}

fn Tap.query() String {
	return self.inner.query()
}

fn var Tap.read(max_bytes UInt?) Bytes?! {
	return self.inner.read(max_bytes)
}

fn var hold Tap.body(limit UInt?) &Bytes! {
	return self.inner.body(limit)
}

fn var Tap.send_headers(status Int, headers &HttpHeaders) Void! {
	self.inner.send_headers(status, with_extra(headers, self.extra))?
	counted(status, 0, self.state)
}

fn var Tap.send(status Int, headers &HttpHeaders, body &Bytes) Void! {
	self.inner.send(status, with_extra(headers, self.extra), body)?
	counted(status, self.sent_length(status, body.length()), self.state)
}

fn var Tap.upgrade(
	allowed_origins, subprotocols &List[String], max_message_bytes UInt?
) WebSocket! {
	return self.inner.upgrade(allowed_origins, subprotocols, max_message_bytes)
}

fn var Tap.write(data &Writable) Void! {
	sent := data.view_bytes().length()
	self.inner.write(data)?
	counted(0, self.sent_length(self.status_so_far(), sent), self.state)
}

// `state` is a slot counting what is sent, which the caller made and reads afterwards.
export fn new_tap(
	inner HttpExchange, extra, request HttpHeaders, state Int? = null
) HttpExchange {
	return Tap(inner: inner, extra: extra, request: request, state: state)
}

// An in-process exchange for `request` whose responses collect in the slot `state`.
export fn test_exchange(request HttpRequest, state Int) HttpExchange {
	return TestExchange(request: request, state: state, held: Bytes(), has_held: false)
}

fn counted(status Int, bytes UInt, slot Int?) Void {
	state := slot

	if state != null {
		var guard = hold[TapState](state)
		if status != 0 { guard.items[0].status = status }
		guard.items[0].bytes += bytes
	}
}

// A copy of the counts held in the slot `state`.
export fn snapshot(state Int) TapState {
	var guard = hold[TapState](state)
	return TapState(status: guard.items[0].status, bytes: guard.items[0].bytes)
}

// `sent` plus the `extra` headers it does not already have.
fn with_extra(sent, extra &HttpHeaders) HttpHeaders {
	var all = sent.clone()
	for name in extra.names() {
		if not all.contains(name) {
			for value in extra.get_all(name) {
				void all.append(name, value)
			}
		}
	}
	return all
}

// A value with one holder at a time, kept in a one-message in-memory pipe whose id is
// the slot: `take_slot` moves it out (waiting while another holder has it) and
// `put_slot` moves it back. The exchange state below lives in one because middleware
// replaces the exchange with a wrapper of its own type, so the value that comes back
// from a handler is not the one that was handed in; the slot is what both sides can
// reach.
export fn new_slot[T](value T) Int {
	pipe := msrt_pipe_new(1)
	void msrt_pipe_write(pipe, value)
	return pipe
}

fn take_slot[T](slot Int) T {
	read := msrt_pipe_read(slot)
	void msrt_promise_wait(read, -1)

	value := msrt_promise_take[T](read) or panic("called get() on null")
	msrt_promise_drop(read)
	return value
}

fn put_slot[T](slot Int, value T) Void {
	void msrt_pipe_write(slot, value)
}

// Ends the pipe of `slot`; call it once, when the last holder is done.
export fn release_slot(slot Int) Void {
	pipe_close_writer(slot)
	pipe_close_reader(slot)
}

// Takes the value out of `slot`; it goes back when the returned `Held` closes.
export fn hold[T](slot Int) Held[T] {
	return Held[T](slot: slot, items: [take_slot[T](slot)], held: true)
}
