// ms: allow_effect ffi

import (
	Bytes from "@std/bytes.ms",
	Ptr, c_fn, c_size from "@std/c.ms",
	HttpHeaders, headers from "@std/net/http.ms",

	ms_serve_rt_call_handler, ms_serve_rt_conn_consume, ms_serve_rt_conn_fill,
	ms_serve_rt_conn_get, ms_serve_rt_conn_set, ms_serve_rt_conn_set_h2_state,
	ms_serve_rt_conn_take_h2, ms_serve_rt_spawn, ms_serve_rt_task_join,
	ms_serve_rt_token_park_at, ms_task_cancel, ms_token_new, msrt_serve_slot_swap,
	msrt_shield_enter, msrt_shield_exit,
	msstd_serve_rt_conn_unread from "@std/internal/abi/net.ms",
	MS_STATUS_OK from "@std/internal/abi/status.ms",
	H2Session, MsH2Event, MsH2Field from "@std/internal/abi/types.ms",
	ms_alloc_zeroed, ms_free from "@std/internal/c/memory.ms",
	header_eq_ci_range, header_valid_name_range,
	header_valid_value_range from "@std/internal/http/headers.ms",
	H2EventKind, H2_CANCEL, H2_INTERNAL_ERROR, H2_NO_ERROR, deliver_h2_data,
	end_h2_input, flush_h2_first, free_h2_stream, h2_event_kind, h2_events,
	h2_finish_out, h2_flush_writer, h2_recv, h2_session_free, h2_session_new,
	h2_submit_goaway, h2_submit_rst, h2_take_fields, h2_writer_loop, remove_h2_stream,
	reset_h2_stream, send_h2_error,
	wake_h2_window from "@std/internal/http/serve_h2_io.ms",
	CONN_IS_CLOSING, CONN_MAX_BODY, CONN_MAX_HEADER, CONN_SET_H2_ACTIVE_STREAMS,
	CONN_SET_IDLE, CONN_TIMEOUT_NS, CONN_UNREAD_LEN, H2Conn, H2DateCache, H2Stream,
	SLOT_METHOD, SLOT_PATH, SLOT_QUERY, ServeConn, ServeEx, admission_problem,
	conn_idle_list, conn_idle_unlist, conn_unadmit, error_plan, free_serve_ex,
	new_serve_ex, serve_addr_to_int, serve_deadline_after, serve_token_free,
	serve_token_post, swap_request_hdrs from "@std/internal/http/serve_types.ms",
	http_target_parse, http_valid_authority from "@std/internal/http/wire.ms",
	I64_MAX, NO_POS from "@std/internal/runtime/errors.ms",
	decimal_value from "@std/internal/text/ascii.ms",
)

// Serving one HTTP/2 request: checking its header fields, running the handler on the
// stream's task, and finishing the stream.

// The pseudo-header fields a request may carry.
enum Pseudo {
	Method
	Path
	Scheme
	Authority
}

type PseudoName {
	name String
	kind Pseudo
}

PSEUDO_HEADERS List[PseudoName] := [
	PseudoName(":method", Pseudo.Method), PseudoName(":path", Pseudo.Path),
	PseudoName(":scheme", Pseudo.Scheme), PseudoName(":authority", Pseudo.Authority)
]
CONNECTION_HEADERS List[String] := [
	"connection", "keep-alive", "proxy-connection", "transfer-encoding", "upgrade"
]

// The request header fields of an HTTP/2 stream, checked as they are read. A nonzero
// `status` is the error response the request earns.
type H2Head {
	status Int
	reason String
	has_scheme, saw_regular, bad_text Bool
	fields HttpHeaders
	method, auth String?
	target Bytes?
	// The `content-length` value seen so far, which later ones must repeat.
	cl_val UInt?
}

fn var H2Head.fail(status Int, reason String) Void {
	self.status = status
	self.reason = reason
}

fn var H2Head.set_method(hold vb &Bytes) Void {
	vlen := vb.length()

	if self.method != null or vlen <= 0 or not header_valid_name_range(vb, 0, vlen) {
		self.fail(400, "invalid :method")
		return
	}

	self.method = vb.decode_utf8() or ""
}

fn var H2Head.set_path(hold vb &Bytes) Void {
	if self.target != null or vb.length() <= 0 {
		self.fail(400, "invalid :path")
		return
	}

	self.target = vb.clone()
}

fn var H2Head.set_scheme(hold vb &Bytes) Void {
	if self.has_scheme or vb.length() <= 0 {
		self.fail(400, "invalid :scheme")
		return
	}

	self.has_scheme = true
}

fn var H2Head.set_authority(hold vb &Bytes) Void {
	if self.auth != null or not http_valid_authority(vb, 0, vb.length()) {
		self.fail(400, "invalid :authority")
		return
	}

	self.auth = vb.decode_utf8() or ""
}

// Checks a pseudo-header and remembers its value.
fn var H2Head.pseudo(kind Pseudo, hold vb &Bytes) Void {
	match kind {
		Method => self.set_method(vb)
		Path => self.set_path(vb)
		Scheme => self.set_scheme(vb)
		Authority => self.set_authority(vb)
	}
}

// Checks a `content-length` field against the others and the body limit.
fn var H2Head.content_length(hold vb &Bytes, max_body Int) Void {
	n := decimal_value(vb, 0, vb.length())

	if n == NO_POS or n > I64_MAX {
		self.fail(400, "invalid Content-Length")
		return
	}

	seen := self.cl_val
	limit := max_body.to_uint64()

	if seen != null and seen != n {
		self.fail(400, "conflicting Content-Length")
	} else if limit != null and n > limit {
		self.fail(413, "invalid or oversized request body")
	} else {
		self.cl_val = n
	}
}

fn var H2Head.regular(hold nb, vb &Bytes, max_body Int) Void {
	self.saw_regular = true

	problem := regular_field_problem(nb, vb)

	if not problem.is_empty() {
		self.fail(400, problem.clone())
		return
	}

	if header_eq_ci_range(nb, 0, nb.length(), "content-length".view_bytes()) {
		self.content_length(vb, max_body)
		if self.status != 0 { return }
	}

	if vb.decode_utf8() == null { self.bad_text = true }
	void self.fields.append(nb.decode_utf8() or "", vb)
}

fn var H2Head.field(hold nb, vb &Bytes, max_body Int) Void {
	if nb.is_empty() or nb[0] != b':' {
		self.regular(nb, vb, max_body)
		return
	}

	kind := pseudo_kind(nb)

	if self.saw_regular {
		self.fail(400, "pseudo-header after regular header")
	} else if kind == null {
		self.fail(400, "unknown pseudo-header")
	} else {
		self.pseudo(kind, vb)
	}
}

fn new_h2_head() H2Head {
	return H2Head(
		status: 0, reason: "", has_scheme: false, saw_regular: false, bad_text: false,
		fields: headers()
	)
}

fn has_uppercase(hold nb &Bytes) Bool {
	for b in nb.values() {
		if b >= b'A' and b <= b'Z' { return true }
	}
	return false
}

fn is_connection_header(hold nb &Bytes) Bool {
	for name in CONNECTION_HEADERS {
		if header_eq_ci_range(nb, 0, nb.length(), name.view_bytes()) { return true }
	}
	return false
}

// Whether a regular field is valid in HTTP/2; the reason it is not, or empty.
fn regular_field_problem(hold nb, vb &Bytes) String {
	nlen := nb.length()
	if has_uppercase(nb) or not header_valid_name_range(nb, 0, nlen) {
		return "invalid HTTP/2 header"
	}
	if not header_valid_value_range(vb, 0, vb.length()) {
		return "invalid HTTP/2 header"
	}
	if is_connection_header(nb) { return "forbidden connection header in HTTP/2" }

	is_te := header_eq_ci_range(nb, 0, nlen, "te".view_bytes())
	if is_te and not header_eq_ci_range(vb, 0, vb.length(), "trailers".view_bytes()) {
		return "invalid TE header in HTTP/2"
	}

	return ""
}

// Which pseudo-header the name is, or null.
fn pseudo_kind(hold nb &Bytes) Pseudo? {
	for entry in PSEUDO_HEADERS {
		if header_eq_ci_range(nb, 0, nb.length(), entry.name.view_bytes()) {
			return entry.kind
		}
	}
	return null
}

// Checks every field of the stream's header list.
fn read_h2_fields(fields &List[MsH2Field], max_body Int) H2Head {
	var head = new_h2_head()
	if fields.is_empty() { head.fail(400, "empty headers") }

	for item in fields {
		if head.status != 0 { break }

		head.field(item.name, item.value, max_body)
	}

	if (
		head.status == 0
		and not (head.method != null and head.target != null and head.has_scheme)
	) {
		head.fail(400, "missing required pseudo-header")
	}
	return head
}

// An HTTP/2 request ready for the handler, or the error it earns.
type H2Request {
	status Int
	reason, method, path, query String
	hdrs HttpHeaders
}

fn refused_h2_request(status Int, reason String) H2Request {
	return H2Request(
		status: status, reason: reason, method: "", path: "", query: "", hdrs: headers()
	)
}

// Turns the checked fields into the request the handler sees.
fn build_h2_request(var head &H2Head) H2Request {
	if head.status != 0 { return refused_h2_request(head.status, head.reason.clone()) }
	if head.bad_text { return refused_h2_request(400, "invalid UTF-8 request") }

	var hdrs = head.fields.clone()
	authority := head.auth

	if authority != null and not authority.is_empty() {
		hdrs.remove("Host")
		void hdrs.append("Host", authority)
	}

	method := head.method
	target := head.target
	if method == null or target == null {
		return refused_h2_request(400, "missing required pseudo-header")
	}

	parsed := http_target_parse(target, 0, target.length())
	if parsed.is_error() {
		return refused_h2_request(400, parsed.err().message.clone())
	}

	tres := parsed.get()
	if tres.path == "*" and method != "OPTIONS" {
		return refused_h2_request(400, "asterisk-form target needs OPTIONS")
	}

	return H2Request(
		status: 0, reason: "", method: method.clone(), path: tres.path.clone(),
		query: tres.query.clone(), hdrs: hdrs
	)
}

// Runs the handler for an admitted request. Returns its failure code, 0 when it did
// not fail.
fn run_h2_handler(ex_ptr Ptr[ServeEx], sp Ptr[H2Stream], var req &H2Request) Int {
	var ex = ex_ptr.read()
	slots := ex.slots
	rt_conn := ex.rt_conn
	if slots == null or rt_conn == null { return 0 }

	ex.is_head = if req.method == "HEAD" { 1 } else { 0 }
	msrt_serve_slot_swap(slots, SLOT_METHOD, req.method)
	msrt_serve_slot_swap(slots, SLOT_PATH, req.path)
	msrt_serve_slot_swap(slots, SLOT_QUERY, req.query)
	swap_request_hdrs(slots, req.hdrs)

	failure := ms_serve_rt_call_handler(
		rt_conn, serve_addr_to_int(ex_ptr.address()), sp.read().deadline_ns, 0
	).to_int()
	conn_unadmit(rt_conn)
	return failure
}

// Completes a stream whose handler returned: answers a failure, sends an empty
// response, or ends the response body.
fn finish_h2_stream(
	ex_ptr Ptr[ServeEx], cptr Ptr[H2Conn], ng Ptr[H2Session], sid, failure Int
) Void {
	var cache = H2DateCache(sec: -1, cached: "")
	var after = ex_ptr.read()

	if failure != 0 and after.response_started == 0 {
		plan := error_plan(after, failure == 3)
		send_h2_error(cptr, cache, sid, plan.status, plan.reason)
	} else if failure != 0 {
		h2_submit_rst(ng, sid, if failure == 3 { H2_CANCEL } else { H2_INTERNAL_ERROR })
		h2_flush_writer(cptr)
	} else if after.response_started == 0 {
		var length UInt? = 0

		if after.headers_sent == 0 {
			after.status = 204
			after.headers_sent = 1
			length = null
		}

		void flush_h2_first(ex_ptr, Bytes(), length, true)
	} else if after.response_closed == 0 {
		h2_finish_out(ng, sid)
		h2_flush_writer(cptr)
	}
}

// Answers or serves a request. Returns -1 when it was answered without running the
// handler, else the handler's failure code (0 when it did not fail).
fn start_h2_request(
	ex_ptr Ptr[ServeEx], rt_conn Ptr[ServeConn], cptr Ptr[H2Conn], sp Ptr[H2Stream],
	var req &H2Request
) Int {
	var cache = H2DateCache(sec: -1, cached: "")
	sid := sp.read().stream_id

	if req.status != 0 {
		send_h2_error(cptr, cache, sid, req.status, req.reason)
		return -1
	}

	problem := admission_problem(rt_conn)

	if not problem.is_empty() {
		send_h2_error(cptr, cache, sid, 503, problem)
		return -1
	}

	return run_h2_handler(ex_ptr, sp, req)
}

// The task of one HTTP/2 stream: serves the request, then frees the stream.
export fn h2_stream_entry(sp Ptr[H2Stream]) Void {
	cptr := sp.read().conn
	rt_conn := sp.read().rt_conn
	deadline := sp.read().deadline_ns

	if cptr == null or rt_conn == null {
		free_h2_stream(sp)
		return
	}

	c := cptr.read()
	ex_ptr := new_serve_ex(rt_conn, sp, c.max_body, c.max_header, deadline)

	if ex_ptr == null {
		remove_h2_stream(cptr, sp)
		free_h2_stream(sp)
		return
	}

	var taken List[MsH2Field] = []
	ng_fields := cptr.read().ng
	if ng_fields != null { taken = h2_take_fields(ng_fields, sp.read().stream_id) }

	var head = read_h2_fields(taken, c.max_body)
	var req = build_h2_request(head)
	failure := start_h2_request(ex_ptr, rt_conn, cptr, sp, req)
	ng := cptr.read().ng
	if failure >= 0 and sp.read().reset == 0 and ng != null {
		finish_h2_stream(ex_ptr, cptr, ng, sp.read().stream_id, failure)
	}
	free_serve_ex(ex_ptr)
	remove_h2_stream(cptr, sp)
	free_h2_stream(sp)
}

// Starts the task of a new stream from its request head.
fn spawn_h2_stream(cptr Ptr[H2Conn], ev &MsH2Event) Void {
	var c = cptr.read()
	rc := c.rt_conn
	ng := c.ng
	if rc == null or ng == null { return }

	ev_sid := ev.stream_id
	raw := ms_alloc_zeroed(c_size[H2Stream]())
	ended := if ev.end_stream != 0 { 1 } else { 0 }
	sp Ptr[H2Stream] := raw
	sp.write(H2Stream(
		conn: cptr, rt_conn: rc, stream_id: ev_sid, token: ms_token_new(0), task: 0,
		end_in: ended, reset: 0, end_stream_init: ended,
		deadline_ns: serve_deadline_after(c.handler_timeout_ns), next: c.streams
	))
	if ev_sid > c.last_stream_id { c.last_stream_id = ev_sid }
	c.streams = sp
	c.stream_count += 1
	ms_serve_rt_conn_set(rc, CONN_SET_H2_ACTIVE_STREAMS, c.stream_count)

	tid := ms_serve_rt_spawn(c_fn(h2_stream_entry), sp, 1)

	if tid == 0 {
		remove_h2_stream(cptr, sp)
		free_h2_stream(sp)
		h2_submit_rst(ng, ev_sid, H2_INTERNAL_ERROR)
		return
	}

	var s2 = sp.read()
	s2.task = tid
}

// A request head arrived: serve it, or answer that it was too large.
fn on_h2_head(cptr Ptr[H2Conn], ev &MsH2Event, var cache &H2DateCache) Void {
	if ev.oversized != 0 {
		send_h2_error(cptr, cache, ev.stream_id, 431, "request header fields too large")
		return
	}

	spawn_h2_stream(cptr, ev)
}

// The peer is going away: answer with our own GOAWAY once.
fn send_goaway(cptr Ptr[H2Conn], ng Ptr[H2Session]) Void {
	var c = cptr.read()
	if c.goaway_sent != 0 { return }

	c.goaway_sent = 1
	h2_submit_goaway(ng, c.last_stream_id, H2_NO_ERROR)
}

// Handles one session event.
fn handle_h2_event(
	cptr Ptr[H2Conn], ng Ptr[H2Session], ev &MsH2Event, var cache &H2DateCache
) Void {
	kind := h2_event_kind(ev.kind)
	if kind != null {
		dispatch_h2_event(cptr, ng, ev, kind, cache)
	}
}

fn dispatch_h2_event(
	cptr Ptr[H2Conn], ng Ptr[H2Session], ev &MsH2Event, kind H2EventKind,
	var cache &H2DateCache
) Void {
	sid := ev.stream_id

	match kind {
		Head => on_h2_head(cptr, ev, cache)
		Data => deliver_h2_data(cptr, sid)
		EndStream => end_h2_input(cptr, sid)
		RstStream => reset_h2_stream(cptr, sid)
		Goaway => send_goaway(cptr, ng)
		Window => wake_h2_window(cptr, sid)
	}
}

// Feeds the buffered input to the session and handles the events it produced. Returns
// false when the session failed.
fn pump_h2_unread(
	rt_conn Ptr[ServeConn], cptr Ptr[H2Conn], ng Ptr[H2Session], var cache &H2DateCache
) Bool {
	unread := msstd_serve_rt_conn_unread(rt_conn)
	ulen := unread.length()
	got := h2_recv(ng, unread)
	ms_serve_rt_conn_consume(rt_conn, ulen)
	if got < 0 { return false }

	for ev in h2_events(ng) {
		handle_h2_event(cptr, ng, ev, cache)
	}
	h2_flush_writer(cptr)
	return true
}

// The session of the connection: the one passed from the TLS handshake, or a new one.
fn open_h2_session(rt_conn Ptr[ServeConn]) Ptr[H2Session]? {
	existing := ms_serve_rt_conn_take_h2(rt_conn)

	if existing != null {
		np Ptr[H2Session] := existing
		return np
	}

	return h2_session_new(ms_serve_rt_conn_get(rt_conn, CONN_MAX_HEADER))
}

// Allocates the connection state and starts its writer task, or returns null.
fn new_h2_conn(rt_conn Ptr[ServeConn], ng Ptr[H2Session]) Ptr[H2Conn]? {
	raw := ms_alloc_zeroed(c_size[H2Conn]())
	cptr Ptr[H2Conn] := raw
	timeout_ns := ms_serve_rt_conn_get(rt_conn, CONN_TIMEOUT_NS)
	out_tok := ms_token_new(0)
	cptr.write(H2Conn(
		rt_conn: rt_conn, ng: ng, out_token: out_tok, settle_token: ms_token_new(0),
		writer_task: 0, pump_dead: 0, writer_done: 0, goaway_sent: 0, last_stream_id: 0,
		stream_count: 0, write_timeout_ns: timeout_ns,
		max_body: ms_serve_rt_conn_get(rt_conn, CONN_MAX_BODY),
		max_header: ms_serve_rt_conn_get(rt_conn, CONN_MAX_HEADER),
		handler_timeout_ns: timeout_ns, streams: null
	))
	ms_serve_rt_conn_set_h2_state(rt_conn, ng, out_tok)

	writer := ms_serve_rt_spawn(c_fn(h2_writer_loop), cptr, 0)
	var c = cptr.read()
	c.writer_task = writer
	return cptr
}

// Waits for input while no stream is open; the server may take an idle connection.
// Returns false when the connection should stop, setting `taken` when it was taken.
fn wait_h2_input(rt_conn Ptr[ServeConn], cptr Ptr[H2Conn], var taken &Bool) Bool {
	idle := cptr.read().stream_count == 0

	if idle {
		ms_serve_rt_conn_set(rt_conn, CONN_SET_IDLE, 1)
		conn_idle_list(rt_conn)
	}

	timeout_ns := ms_serve_rt_conn_get(rt_conn, CONN_TIMEOUT_NS)
	fst := ms_serve_rt_conn_fill(
		rt_conn, if idle { serve_deadline_after(timeout_ns) } else { -1 }
	)

	if idle and conn_idle_unlist(rt_conn) != 0 {
		taken = true
		return false
	}

	if idle { ms_serve_rt_conn_set(rt_conn, CONN_SET_IDLE, 0) }
	return fst.to_int() == MS_STATUS_OK
}

// Serves the connection until it closes, goes away, or is taken. Returns whether the
// server took it.
fn run_h2_conn(rt_conn Ptr[ServeConn], cptr Ptr[H2Conn], ng Ptr[H2Session]) Bool {
	var cache = H2DateCache(sec: -1, cached: "")
	var taken = false

	while true {
		h2_flush_writer(cptr)

		if ms_serve_rt_conn_get(rt_conn, CONN_UNREAD_LEN) > 0 {
			if not pump_h2_unread(rt_conn, cptr, ng, cache) { break }

			continue
		}

		if ms_serve_rt_conn_get(rt_conn, CONN_IS_CLOSING) != 0 {
			send_goaway(cptr, ng)
			h2_flush_writer(cptr)
			if cptr.read().stream_count == 0 { break }
		}

		if not wait_h2_input(rt_conn, cptr, taken) { break }
	}

	return taken
}

// Resets every open stream and waits for their tasks to finish.
fn stop_h2_streams(cptr Ptr[H2Conn]) Void {
	var cur = cptr.read().streams

	while cur != null {
		sp := cur
		if sp == null { break }

		var sr = sp.read()
		cur = sr.next
		sr.reset = 1
		serve_token_post(sr.token)
		if sr.task != 0 { ms_task_cancel(sr.task) }
	}

	msrt_shield_enter()
	while cptr.read().stream_count > 0 {
		void ms_serve_rt_token_park_at(cptr.read().settle_token, -1)
	}
	msrt_shield_exit()
}

export fn serve_h2_conn(rt_conn Ptr[ServeConn]) Void {
	ng_opt := open_h2_session(rt_conn)
	if ng_opt == null { return }

	ng Ptr[H2Session] := ng_opt
	cptr := new_h2_conn(rt_conn, ng)

	if cptr == null {
		h2_session_free(ng)
		return
	}

	taken := run_h2_conn(rt_conn, cptr, ng)
	var ce = cptr.read()
	ce.pump_dead = 1
	if not taken { stop_h2_streams(cptr) }
	serve_token_post(ce.out_token)
	ms_serve_rt_task_join(ce.writer_task)

	if not taken {
		ms_serve_rt_conn_set_h2_state(rt_conn, null, 0)
		h2_session_free(ng)
	}

	serve_token_free(ce.out_token)
	serve_token_free(ce.settle_token)
	ms_free(cptr)
}
