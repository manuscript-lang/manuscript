// ms: allow_effect ffi

import (
	Bytes, BytesBuilder from "@std/bytes.ms",
	Ptr from "@std/c.ms",
	Writable from "@std/core.ms",
	HttpExchange, HttpHeaders, HttpMethod, HttpRequest, HttpResponse, headers,
	read_body from "@std/net/http.ms",
	WebSocket from "@std/net/websocket.ms",

	body_allowed from "@std/internal/http/serve.ms",
	invalid_input, resource_closed from "@std/internal/runtime/errors.ms",
	ptr_alloc, ptr_free, ptr_ref from "@std/internal/runtime/mem.ms",
)

// The in-process exchanges and shared state behind `Router.call` and the middleware in
// router.ms: slots, the test exchange, and the tap that counts what an exchange sends.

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
	state Ptr[TestState]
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
	var state = ptr_ref[TestState](self.state)
	state.closed = true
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

	var state = ptr_ref[TestState](self.state)
	if state.closed {
		return error(resource_closed())
	}

	chunk := state.unread.clone()
	state.unread = null

	bytes := chunk

	if bytes != null {
		if bytes.length() == 0 { return ok(null) }

		var n = bytes.length()
		if max < n { n = max }
		if n < bytes.length() {
			state.unread = bytes.slice(n, bytes.length()).get()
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

	var state = ptr_ref[TestState](self.state)
	if state.closed {
		return error(resource_closed())
	}
	if state.sent { return error(invalid_input()) }

	state.status = status
	state.head = headers.clone()
	state.sent = true
}

fn var TestExchange.send(status Int, headers &HttpHeaders, body &Bytes) Void! {
	self.send_headers(status, headers)?

	var state = ptr_ref[TestState](self.state)
	state.complete = true
	if self.request.method.to_string() == "HEAD" or not body_allowed(status) {
		return ok()
	}

	state.body.append_bytes(body)
}

fn var TestExchange.upgrade(
	allowed_origins, subprotocols &List[String], max_message_bytes UInt?
) WebSocket! {
	return error(Error("router: WebSocket upgrades need a server", kind: "ENOTSUP"))
}

fn var TestExchange.write(data &Writable) Void! {
	var state = ptr_ref[TestState](self.state)
	if state.closed {
		return error(resource_closed())
	}
	if not state.sent or state.complete {
		return error(invalid_input())
	}
	if not body_allowed(state.status) {
		return error(invalid_input())
	}
	if self.request.method.to_string() == "HEAD" { return ok() }

	state.body.append_bytes(data.view_bytes())
}

// The response a test exchange collected: 204 with no body when the handler sent
// nothing.
export fn finished(state Ptr[TestState]) HttpResponse! {
	var s = ptr_ref[TestState](state)
	if not s.sent {
		return ok(HttpResponse(status: 204, headers: headers(), body: "".to_bytes()))
	}

	return ok(
		HttpResponse(
			status: s.status, headers: s.head.clone(), body: s.body.drain()
		)
	)
}

// What a wrapped exchange has sent so far.
type TapState {
	// The status the response went out with; zero before it is sent.
	status Int
	// The body bytes sent so far.
	bytes UInt
	// Reference count shared between the caller's TapGuard and the Tap exchange.
	refs Int = 1
}

// Owns a reference to a shared `TapState` allocation.
type TapGuard {
	state Ptr[TapState]
}

fn move TapGuard.drop() Void {
	release_tap(self.state)
}

fn TapGuard.retain() TapGuard {
	var s = ptr_ref[TapState](self.state)
	s.refs += 1
	return TapGuard(state: self.state)
}

fn release_tap(slot Ptr[TapState]) Void {
	var s = ptr_ref[TapState](slot)
	s.refs -= 1
	if s.refs <= 0 { ptr_free(slot) }
}

export fn new_tap_state() TapGuard {
	return TapGuard(state: ptr_alloc(TapState(status: 0, bytes: 0, refs: 1)))
}

fn status_of(slot &TapGuard?) Int {
	if slot != null {
		seen := snapshot(slot.state).status
		if seen != 0 { return seen }
	}

	return 200
}

// An exchange that passes everything to `inner`, adds `extra` to the headers of its
// response, and counts the status and body bytes sent.
type Tap {
	inner HttpExchange
	extra, request HttpHeaders
	state TapGuard?
}

// The body bytes the exchange transmits: null for HEAD or a status that forbids a
// body.
fn Tap.sent_length(status Int, length UInt) UInt {
	if self.inner.method() == HttpMethod.Head or not body_allowed(status) { return 0 }
	return length
}

// The status the response headers went out with, or 200 before any are sent.
fn Tap.status_so_far() Int {
	return status_of(self.state)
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

// `state` is a refcounted slot counting what is sent, which the caller shares and reads afterwards.
export fn new_tap(
	inner HttpExchange, extra, request HttpHeaders, state TapGuard?
) HttpExchange {
	return Tap(inner: inner, extra: extra, request: request, state: state)
}

// An in-process exchange for `request` whose responses collect in the slot `state`.
export fn test_exchange(request HttpRequest, state Ptr[TestState]) HttpExchange {
	return TestExchange(request: request, state: state, held: Bytes(), has_held: false)
}

fn counted(status Int, bytes UInt, slot &TapGuard?) Void {
	if slot != null {
		var s = ptr_ref[TapState](slot.state)
		if status != 0 { s.status = status }
		s.bytes += bytes
	}
}

// A copy of the counts held in the slot `state`.
export fn snapshot(state Ptr[TapState]) TapState {
	seen := ptr_ref[TapState](state)
	return TapState(status: seen.status, bytes: seen.bytes)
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
