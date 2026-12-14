// ms: allow_effect ffi

import (
	Bytes from "@std/bytes.ms",
	Ptr, c_fn, c_size from "@std/c.ms",
	HttpHeaders, headers from "@std/net/http.ms",

	ms_h2_events, ms_h2_finish, ms_h2_recv, ms_h2_session_free, ms_h2_session_new,
	ms_h2_submit_goaway, ms_h2_submit_rst, ms_h2_take_fields, ms_serve_rt_call_handler,
	ms_serve_rt_conn_consume, ms_serve_rt_conn_get, ms_serve_rt_conn_set,
	ms_serve_rt_conn_set_h2_state, ms_serve_rt_conn_slot, ms_serve_rt_conn_take_h2,
	ms_serve_rt_spawn, ms_serve_rt_task_join, ms_serve_rt_token_park_at, ms_task_cancel,
	msrt_shield_enter, msrt_shield_exit,
	msstd_serve_rt_conn_unread from "@std/internal/abi/net.ms",
	ms_token_new from "@std/internal/abi/runtime.ms",
	MS_STATUS_OK from "@std/internal/abi/status.ms",
	H2Session, MsH2Event, MsH2Field from "@std/internal/abi/types.ms",
	ms_alloc_zeroed, ms_free from "@std/internal/c/memory.ms",
	header_eq_ci_range, header_valid_name_range,
	header_valid_value_range from "@std/internal/http/headers.ms",
	H2_CANCEL, H2_INTERNAL_ERROR, H2_NO_ERROR, end_h2_input, flush_h2_first,
	free_h2_stream, h2_flush_writer, h2_writer_loop, remove_h2_stream, reset_h2_stream,
	send_h2_error, wake_h2_window from "@std/internal/http/serve_h2_io.ms",
	CONN_IS_CLOSING, CONN_MAX_BODY, CONN_MAX_HEADER, CONN_SET_H2_ACTIVE_STREAMS,
	CONN_TIMEOUT_NS, CONN_UNREAD_LEN, H2Conn, H2Stream, ServeConn, ServeEx,
	admission_problem, alloc_ex_slot, error_plan, free_ex_slot, new_serve_ex, put_ex,
	serve_addr_to_int, serve_deadline_after, serve_token_free, serve_token_post,
	take_ex, wait_conn_input from "@std/internal/http/serve_types.ms",
	http_target_parse, http_valid_authority from "@std/internal/http/wire.ms",
	decimal_value from "@std/internal/text/ascii.ms",
)

CONNECTION_HEADERS List[String] := [
	"connection", "keep-alive", "proxy-connection", "transfer-encoding", "upgrade"
]

type H2Head {
	status Int = 0
	reason String = ""
	has_scheme, saw_regular, bad_text Bool = false
	fields HttpHeaders = headers()
	method, auth String?
	target Bytes?
	cl_val UInt?
}

fn var H2Head.fail(status Int, reason String) Void {
	self.status = status
	self.reason = reason
}

fn var H2Head.set_method(hold vb &Bytes) Void {
	if (
		self.method != null or vb.is_empty()
		or not header_valid_name_range(vb, 0, vb.length())
	) {
		self.fail(400, "invalid :method")
		return
	}

	self.method = vb.decode_utf8() or ""
}

fn var H2Head.set_authority(hold vb &Bytes) Void {
	if self.auth != null or not http_valid_authority(vb, 0, vb.length()) {
		self.fail(400, "invalid :authority")
		return
	}

	self.auth = vb.decode_utf8() or ""
}

fn var H2Head.pseudo(hold nb, vb &Bytes) Void {
	if nb == ":method".view_bytes() {
		self.set_method(vb)
	} else if nb == ":path".view_bytes() {
		if self.target != null or vb.is_empty() {
			self.fail(400, "invalid :path")
		} else {
			self.target = vb.clone()
		}
	} else if nb == ":scheme".view_bytes() {
		if self.has_scheme or vb.is_empty() {
			self.fail(400, "invalid :scheme")
		} else {
			self.has_scheme = true
		}
	} else if nb == ":authority".view_bytes() {
		self.set_authority(vb)
	} else {
		self.fail(400, "unknown pseudo-header")
	}
}

fn var H2Head.content_length(hold vb &Bytes, max_body Int) Void {
	n := decimal_value(vb, 0, vb.length())

	if n == null {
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
	} else if self.saw_regular {
		self.fail(400, "pseudo-header after regular header")
	} else {
		self.pseudo(nb, vb)
	}
}

fn has_uppercase(hold nb &Bytes) Bool {
	for i in 0..nb.length() {
		b := nb.get(i)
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

fn regular_field_problem(hold nb, vb &Bytes) String {
	nlen := nb.length()
	if (
		has_uppercase(nb) or not header_valid_name_range(nb, 0, nlen)
		or not header_valid_value_range(vb, 0, vb.length())
	) {
		return "invalid HTTP/2 header"
	}
	if is_connection_header(nb) { return "forbidden connection header in HTTP/2" }

	is_te := header_eq_ci_range(nb, 0, nlen, "te".view_bytes())
	if is_te and not header_eq_ci_range(vb, 0, vb.length(), "trailers".view_bytes()) {
		return "invalid TE header in HTTP/2"
	}

	return ""
}

fn read_h2_fields(fields &List[MsH2Field], max_body Int) H2Head {
	var head = H2Head()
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

type H2Request {
	status Int = 0
	reason, method, path, query String = ""
	hdrs HttpHeaders = headers()
}

fn build_h2_request(var head &H2Head) H2Request {
	if head.status != 0 {
		return H2Request(status: head.status, reason: head.reason.clone())
	}
	if head.bad_text {
		return H2Request(status: 400, reason: "invalid UTF-8 request")
	}

	var hdrs = head.fields.clone()
	authority := head.auth

	if authority != null and not authority.is_empty() {
		hdrs.remove("Host")
		void hdrs.append("Host", authority)
	}

	method := head.method
	target := head.target
	if method == null or target == null {
		return H2Request(status: 400, reason: "missing required pseudo-header")
	}

	parsed := http_target_parse(target, 0, target.length())
	if parsed.is_error() {
		return H2Request(status: 400, reason: parsed.err().message.clone())
	}

	tres := parsed.get()
	if tres.path == "*" and method != "OPTIONS" {
		return H2Request(status: 400, reason: "asterisk-form target needs OPTIONS")
	}

	return H2Request(
		method: method.clone(), path: tres.path.clone(), query: tres.query.clone(),
		hdrs: hdrs
	)
}

fn finish_h2_stream(
	var ex &ServeEx, cptr Ptr[H2Conn], ng Ptr[H2Session], sid, failure Int
) Void {
	if failure != 0 and not ex.response_started {
		plan := error_plan(ex, failure == 3)
		send_h2_error(cptr, sid, plan.status, plan.reason)
	} else if failure != 0 {
		ms_h2_submit_rst(
			ng, sid, if failure == 3 { H2_CANCEL } else { H2_INTERNAL_ERROR }
		)
		h2_flush_writer(cptr)
	} else if not ex.response_started {
		var length UInt? = 0

		if not ex.headers_sent {
			ex.status = 204
			ex.headers_sent = true
			length = null
		}

		void flush_h2_first(ex, Bytes(), length, true)
	} else if not ex.response_closed {
		ms_h2_finish(ng, sid)
		h2_flush_writer(cptr)
	}
}

fn h2_stream_entry(sp Ptr[H2Stream]) Void {
	cptr := sp.read().conn
	rt_conn := sp.read().rt_conn
	deadline := sp.read().deadline_ns

	if cptr == null or rt_conn == null {
		free_h2_stream(sp)
		return
	}

	c := cptr.read()
	sid := sp.read().stream_id
	var taken List[MsH2Field] = []
	ng_fields := cptr.read().ng
	if ng_fields != null {
		taken = ms_h2_take_fields(ng_fields, sid).get_or([])
	}

	var head = read_h2_fields(taken, c.max_body)
	var req = build_h2_request(head)

	if req.status != 0 {
		send_h2_error(cptr, sid, req.status, req.reason)
		remove_h2_stream(cptr, sp)
		free_h2_stream(sp)
		return
	}

	problem := admission_problem(rt_conn)

	if not problem.is_empty() {
		send_h2_error(cptr, sid, 503, problem)
		remove_h2_stream(cptr, sp)
		free_h2_stream(sp)
		return
	}

	var ex = new_serve_ex(rt_conn, sp, c.max_body, c.max_header, deadline)
	ex.is_head = req.method == "HEAD"
	ex.method = req.method.clone()
	ex.path = req.path.clone()
	ex.query = req.query.clone()
	ex.req_hdrs = req.hdrs.clone()

	slot := alloc_ex_slot()
	put_ex(slot, ex)

	failure := ms_serve_rt_call_handler(
		rt_conn, serve_addr_to_int(slot.address()), deadline, 0
	).to_int()
	ex = take_ex(slot)
	free_ex_slot(slot)
	void ms_serve_rt_conn_slot(rt_conn, 0)

	ng := cptr.read().ng
	if sp.read().reset == 0 and ng != null {
		finish_h2_stream(ex, cptr, ng, sid, failure)
	}
	remove_h2_stream(cptr, sp)
	free_h2_stream(sp)
}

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
		ms_h2_submit_rst(ng, ev_sid, H2_INTERNAL_ERROR)
		return
	}

	var s2 = sp.read()
	s2.task = tid
}

fn send_goaway(cptr Ptr[H2Conn], ng Ptr[H2Session]) Void {
	var c = cptr.read()
	if c.goaway_sent != 0 { return }

	c.goaway_sent = 1
	ms_h2_submit_goaway(ng, c.last_stream_id, H2_NO_ERROR)
}

fn handle_h2_event(cptr Ptr[H2Conn], ng Ptr[H2Session], ev &MsH2Event) Void {
	sid := ev.stream_id

	match ev.kind {
		1 => {
			if ev.oversized != 0 {
				send_h2_error(cptr, sid, 431, "request header fields too large")
			} else {
				spawn_h2_stream(cptr, ev)
			}
		}
		2 => wake_h2_window(cptr, sid)
		3 => end_h2_input(cptr, sid)
		4 => reset_h2_stream(cptr, sid)
		5 => send_goaway(cptr, ng)
		6 => wake_h2_window(cptr, sid)
		_ => return
	}
}

fn pump_h2_unread(rt_conn Ptr[ServeConn], cptr Ptr[H2Conn], ng Ptr[H2Session]) Bool {
	unread := msstd_serve_rt_conn_unread(rt_conn)
	ulen := unread.length()
	got := ms_h2_recv(ng, unread)
	ms_serve_rt_conn_consume(rt_conn, ulen)
	if got < 0 { return false }

	for ev in ms_h2_events(ng).get_or([]) {
		handle_h2_event(cptr, ng, ev)
	}
	h2_flush_writer(cptr)
	return true
}

fn open_h2_session(rt_conn Ptr[ServeConn]) Ptr[H2Session]? {
	existing := ms_serve_rt_conn_take_h2(rt_conn)

	if existing != null {
		np Ptr[H2Session] := existing
		return np
	}

	return ms_h2_session_new(ms_serve_rt_conn_get(rt_conn, CONN_MAX_HEADER))
}

fn new_h2_conn(rt_conn Ptr[ServeConn], ng Ptr[H2Session]) Ptr[H2Conn] {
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

fn run_h2_conn(rt_conn Ptr[ServeConn], cptr Ptr[H2Conn], ng Ptr[H2Session]) Bool {
	var taken = false

	while true {
		h2_flush_writer(cptr)

		if ms_serve_rt_conn_get(rt_conn, CONN_UNREAD_LEN) > 0 {
			if not pump_h2_unread(rt_conn, cptr, ng) { break }

			continue
		}

		if ms_serve_rt_conn_get(rt_conn, CONN_IS_CLOSING) != 0 {
			send_goaway(cptr, ng)
			h2_flush_writer(cptr)
			if cptr.read().stream_count == 0 { break }
		}

		idle := cptr.read().stream_count == 0
		dl := if idle {
			serve_deadline_after(ms_serve_rt_conn_get(rt_conn, CONN_TIMEOUT_NS))
		} else {
			-1
		}
		if wait_conn_input(rt_conn, idle, dl, taken) != MS_STATUS_OK { break }
	}

	return taken
}

export fn serve_h2_conn(rt_conn Ptr[ServeConn]) Void {
	ng_opt := open_h2_session(rt_conn)
	if ng_opt == null { return }

	ng Ptr[H2Session] := ng_opt
	cptr := new_h2_conn(rt_conn, ng)
	taken := run_h2_conn(rt_conn, cptr, ng)
	var ce = cptr.read()
	ce.pump_dead = 1

	out_tok := ce.out_token
	settle_tok := ce.settle_token
	wtask := ce.writer_task
	if not taken { stop_h2_streams(cptr) }
	serve_token_post(out_tok)
	ms_serve_rt_task_join(wtask)

	if not taken {
		ms_serve_rt_conn_set_h2_state(rt_conn, null, 0)
		ms_h2_session_free(ng)
	}

	serve_token_free(out_tok)
	serve_token_free(settle_tok)
	ms_free(cptr)
}
