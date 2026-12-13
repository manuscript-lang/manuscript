// ms: allow_effect ffi

import (
	Bytes from "@std/bytes.ms",
	Ptr from "@std/c.ms",
	Error from "@std/core.ms",
	HttpHeaders, headers from "@std/net/http.ms",

	* as net_abi from "@std/internal/abi/net.ms",
	ms_h2_consume, ms_h2_events, ms_h2_finish, ms_h2_inbox_len, ms_h2_read, ms_h2_recv,
	ms_h2_session_free, ms_h2_session_new, ms_h2_submit_goaway, ms_h2_submit_head,
	ms_h2_submit_rst, ms_h2_take_fields, ms_h2_want_write, ms_h2_window_available,
	ms_h2_write_data from "@std/internal/abi/net.ms",
	H2Session, MsH2Event, MsH2Field from "@std/internal/abi/types.ms",
	count_of from "@std/internal/c/int.ms",
	ms_free from "@std/internal/c/memory.ms",
	* as srv from "@std/internal/http/serve_types.ms",
	ServeConn, ServeSlots, conn_close from "@std/internal/http/serve_types.ms",
	http_detect_content_type from "@std/internal/http/wire.ms",
	resource_closed, timed_out from "@std/internal/runtime/errors.ms",
	ascii_lower_text from "@std/internal/text/ascii.ms",
)

// HTTP/2 server session: the calls the connection loop and the stream tasks make. The
// session is a C object (src/runtime/std/h2_session.c); this module builds the plain
// values it takes (response fields) and names its calls.

export fn h2_session_new(max_header_bytes Int) Ptr[H2Session]? {
	return ms_h2_session_new(max_header_bytes)
}

export fn h2_session_free(st Ptr[H2Session]?) Void {
	if st != null { ms_h2_session_free(st) }
}

export fn h2_recv(st Ptr[H2Session], hold data &Bytes) Int {
	return ms_h2_recv(st, data)
}

export fn h2_want_write(st Ptr[H2Session]) Bool {
	return ms_h2_want_write(st)
}

export fn h2_consume(st Ptr[H2Session], stream_id Int, n UInt) Void {
	ms_h2_consume(st, stream_id, n)
}

export fn h2_window_available(st Ptr[H2Session], stream_id Int) Int {
	return ms_h2_window_available(st, stream_id)
}

// The events since the last call, in order.
export fn h2_events(st Ptr[H2Session]) List[MsH2Event] {
	return ms_h2_events(st).get_or([])
}

// The request fields of the stream; empty when the stream is gone.
export fn h2_take_fields(st Ptr[H2Session], stream_id Int) List[MsH2Field] {
	return ms_h2_take_fields(st, stream_id).get_or([])
}

export fn h2_inbox_len(st Ptr[H2Session], stream_id Int) UInt {
	return ms_h2_inbox_len(st, stream_id)
}

// Up to `max` bytes of the stream's request body.
export fn h2_read(st Ptr[H2Session], stream_id Int, max UInt) Bytes {
	return ms_h2_read(st, stream_id, max)
}

// What the response head carries beyond the headers.
export type H2Head {
	status Int
	content_type, date String
	nosniff, has_body Bool
	// The `content-length` to add, or null for none.
	content_len UInt?
}

fn add_field(var fields &List[MsH2Field], name &String, value Bytes) Void {
	fields.append(MsH2Field(name: name.to_bytes(), value: value))
}

// Response fields in wire order.
fn head_fields(hdrs &HttpHeaders, head &H2Head) List[MsH2Field] {
	var fields List[MsH2Field] = []
	add_field(fields, ":status", f"{head.status}".to_bytes())
	if not head.content_type.is_empty() {
		add_field(fields, "content-type", head.content_type.to_bytes())
	}

	for name in hdrs.names() {
		lname := ascii_lower_text(name)
		for value in hdrs.get_all_bytes(name) or [] {
			add_field(fields, lname, value)
		}
	}

	length := head.content_len
	if length != null {
		add_field(fields, "content-length", f"{length}".to_bytes())
	}
	if not head.date.is_empty() { add_field(fields, "date", head.date.to_bytes()) }
	if head.nosniff {
		add_field(fields, "x-content-type-options", "nosniff".to_bytes())
	}
	return fields
}

export fn h2_submit_head(
	st Ptr[H2Session], stream_id Int, hdrs &HttpHeaders, head &H2Head
) Bool {
	return ms_h2_submit_head(st, stream_id, head_fields(hdrs, head), head.has_body)
}

export fn h2_write_data(st Ptr[H2Session], stream_id Int, hold data &Bytes) Bool {
	return ms_h2_write_data(st, stream_id, data)
}

export fn h2_finish_out(st Ptr[H2Session], stream_id Int) Void {
	ms_h2_finish(st, stream_id)
}

export fn h2_submit_rst(st Ptr[H2Session], stream_id, err_code Int) Void {
	ms_h2_submit_rst(st, stream_id, err_code)
}

export fn h2_submit_goaway(st Ptr[H2Session], last_stream_id, err_code Int) Void {
	ms_h2_submit_goaway(st, last_stream_id, err_code)
}

// What the session reports about a stream, as the C session numbers it (1 to 6).
export enum H2EventKind {
	Head
	Data
	EndStream
	RstStream
	Goaway
	Window
}

// The event kind for the session's number, or null for one this side ignores.
export fn h2_event_kind(code Int) H2EventKind? {
	return match code {
		1 => H2EventKind.Head
		2 => H2EventKind.Data
		3 => H2EventKind.EndStream
		4 => H2EventKind.RstStream
		5 => H2EventKind.Goaway
		6 => H2EventKind.Window
		_ => null
	}
}

export H2_NO_ERROR := 0
export H2_INTERNAL_ERROR := 2
export H2_CANCEL := 8

fn find_h2_stream(cptr Ptr[srv.H2Conn], stream_id Int) Ptr[srv.H2Stream]? {
	var cur = cptr.read().streams

	while cur != null {
		c := cur
		if c == null { break }

		s := c.read()
		if s.stream_id == stream_id { return c }

		cur = s.next
	}

	return null
}

// Unlinks the stream from its connection and tells the connection when it is the last.
export fn remove_h2_stream(cptr Ptr[srv.H2Conn], sp Ptr[srv.H2Stream]) Void {
	var c = cptr.read()
	var prev Ptr[srv.H2Stream]? = null
	var cur = c.streams

	while cur != null {
		node := cur
		if node == null { break }

		s := node.read()

		if node.equals(sp) {
			p := prev

			if p != null {
				var ps = p.read()
				ps.next = s.next
			} else {
				c.streams = s.next
			}

			if c.stream_count > 0 { c.stream_count -= 1 }
			break
		}

		prev = node
		cur = s.next
	}

	rc := c.rt_conn
	if rc != null {
		net_abi.ms_serve_rt_conn_set(rc, srv.CONN_SET_H2_ACTIVE_STREAMS, c.stream_count)
	}
	if c.stream_count == 0 and c.settle_token != 0 {
		srv.serve_token_post(c.settle_token)
	}
}

export fn free_h2_stream(sp Ptr[srv.H2Stream]) Void {
	s := sp.read()
	srv.serve_token_free(s.token)
	ms_free(sp)
}

// Request data arrived for the stream: wakes its task, which reads it from the session.
export fn deliver_h2_data(cptr Ptr[srv.H2Conn], stream_id Int) Void {
	found := find_h2_stream(cptr, stream_id)
	if found != null { srv.serve_token_post(found.read().token) }
}

// Wakes the stream's task when the window opens; stream 0 wakes every stream.
export fn wake_h2_window(cptr Ptr[srv.H2Conn], stream_id Int) Void {
	if stream_id != 0 {
		found := find_h2_stream(cptr, stream_id)
		if found != null { srv.serve_token_post(found.read().token) }
		return
	}

	var cur = cptr.read().streams

	while cur != null {
		c := cur
		if c == null { break }

		s := c.read()
		srv.serve_token_post(s.token)
		cur = s.next
	}
}

// The peer finished sending the stream's request.
export fn end_h2_input(cptr Ptr[srv.H2Conn], stream_id Int) Void {
	found := find_h2_stream(cptr, stream_id)
	if found == null { return }

	var s = found.read()
	s.end_in = 1
	srv.serve_token_post(s.token)
}

// The peer reset the stream: wake and cancel its task.
export fn reset_h2_stream(cptr Ptr[srv.H2Conn], stream_id Int) Void {
	found := find_h2_stream(cptr, stream_id)
	if found == null { return }

	var s = found.read()
	s.reset = 1
	srv.serve_token_post(s.token)
	if s.task != 0 { net_abi.ms_task_cancel(s.task) }
}

export fn h2_flush_writer(cptr Ptr[srv.H2Conn]) Void {
	c := cptr.read()
	ng := c.ng
	if ng != null and h2_want_write(ng) { srv.serve_token_post(c.out_token) }
}

// Whether the writer has nothing left to do: the connection was handed off or the
// reader stopped.
fn writer_stopped(rc Ptr[ServeConn], c &srv.H2Conn) Bool {
	return net_abi.ms_serve_rt_conn_get(rc, srv.CONN_H2_HANDED) != 0 or c.pump_dead != 0
}

export fn h2_writer_loop(cptr Ptr[srv.H2Conn]) Void {
	while true {
		c := cptr.read()
		rc := c.rt_conn
		ng := c.ng
		if rc == null or ng == null or writer_stopped(rc, c) { break }

		sent := net_abi.ms_h2_send_pending(
			ng, rc, srv.serve_deadline_after(c.write_timeout_ns)
		)

		if sent < 0 {
			conn_close(rc)
			break
		}

		if sent > 0 { continue }
		if writer_stopped(rc, c) { break }

		net_abi.ms_serve_rt_conn_set(rc, srv.CONN_SET_H2_WRITER_PARKED, 1)
		void net_abi.ms_serve_rt_token_park_at(c.out_token, -1)
		net_abi.ms_serve_rt_conn_set(rc, srv.CONN_SET_H2_WRITER_PARKED, 0)
	}

	var cw = cptr.read()
	cw.writer_done = 1
}

// The pieces of an exchange's HTTP/2 stream that writing needs.
type H2Out {
	sp Ptr[srv.H2Stream]
	cptr Ptr[srv.H2Conn]
	ng Ptr[H2Session]
	slots Ptr[ServeSlots]
	sid Int
}

// The stream, connection and session of the exchange, or null when any is gone.
fn h2_out_of(box &srv.ServeEx) H2Out? {
	sp := box.h2_stream
	slots := box.slots
	if sp == null or slots == null { return null }

	cptr := sp.read().conn
	if cptr == null { return null }

	ng := cptr.read().ng
	if ng == null { return null }

	return H2Out(sp: sp, cptr: cptr, ng: ng, slots: slots, sid: sp.read().stream_id)
}

// Waits on the stream's token until it is posted, the deadline passes, or the task is
// cancelled.
fn park_h2(token UInt64, deadline Int) Void! {
	pr := net_abi.ms_serve_rt_token_park_at(token, deadline)
	if pr == 1 { return error(timed_out()) }
	if pr == 2 { return error(Error("cancelled", kind: "ECANCELED")) }
}

// Reads the next request bytes of the stream, at most `max`, and gives the window back
// to the peer.
fn pop_h2_chunk(
	box_ptr Ptr[srv.ServeEx], sp Ptr[srv.H2Stream], ng Ptr[H2Session], has_max Bool,
	max UInt
) Bytes! {
	var box = box_ptr.read()
	s := sp.read()
	avail := h2_inbox_len(ng, s.stream_id)
	take := if has_max and max < avail { max } else { avail }
	max_body := box.max_body.to_uint64()

	if max_body != null {
		if box.body_read >= max_body or take > max_body - box.body_read {
			box.body_oversized = 1
			return error(Error("request body too large", kind: "EOVERFLOW"))
		}
	}

	out := h2_read(ng, s.stream_id, take)
	cptr := s.conn

	if cptr != null {
		h2_consume(ng, s.stream_id, take)
		h2_flush_writer(cptr)
	}

	box.body_read += take
	return ok(out)
}

// The session of the stream's connection, or null when either is gone.
fn stream_session(s &srv.H2Stream) Ptr[H2Session]? {
	cptr := s.conn
	if cptr == null { return null }

	return cptr.read().ng
}

export fn read_h2_body(box_ptr Ptr[srv.ServeEx], has_max Bool, max UInt) Bytes?! {
	box := box_ptr.read()
	sp := box.h2_stream
	if sp == null { return error(resource_closed()) }

	while true {
		s := sp.read()
		ng := stream_session(s)

		if ng != null and h2_inbox_len(ng, s.stream_id) > 0 {
			chunk := pop_h2_chunk(box_ptr, sp, ng, has_max, max)?
			return ok(chunk)
		}

		if s.reset != 0 { return error(Error("stream reset", kind: "EIO")) }
		if s.end_in != 0 { return ok(null) }

		park_h2(s.token, box.deadline_ns)?
	}
}

// Sends as much of `data[sent..]` as the peer's window allows, or waits for the window
// to open. Returns the bytes sent.
fn send_h2_window(
	box_ptr Ptr[srv.ServeEx], o &H2Out, hold data &Bytes, sent UInt, end_now Bool
) UInt! {
	var box = box_ptr.read()
	s := o.sp.read()
	if s.reset != 0 { return error(Error("stream reset", kind: "EIO")) }

	win := count_of(h2_window_available(o.ng, o.sid))

	if win == 0 {
		h2_flush_writer(o.cptr)
		park_h2(s.token, box.deadline_ns)?
		return ok(0)
	}

	rem := data.length() - sent
	chunk := if win < rem { win } else { rem }
	if not h2_write_data(o.ng, o.sid, data.view(sent, sent + chunk)) {
		return error(Error("stream write failed", kind: "EIO"))
	}

	box.resp_written += chunk
	if chunk == rem and end_now { h2_finish_out(o.ng, o.sid) }
	h2_flush_writer(o.cptr)
	return ok(chunk)
}

export fn write_h2_body(
	box_ptr Ptr[srv.ServeEx], hold data &Bytes, end_now Bool
) Void! {
	box := box_ptr.read()
	out := h2_out_of(box)
	if out == null { return error(resource_closed()) }

	if box.is_head != 0 or data.is_empty() {
		if end_now {
			h2_finish_out(out.ng, out.sid)
			h2_flush_writer(out.cptr)
		}

		return ok()
	}

	var sent UInt = 0
	while sent < data.length() {
		sent += send_h2_window(box_ptr, out, data, sent, end_now)?
	}
}

type H2HeadValues {
	date_val, ct_val String
	content_len UInt?
}

// The values the response head adds on top of the staged headers.
fn h2_head_values(
	var box &srv.ServeEx, slots Ptr[ServeSlots], hold staged &HttpHeaders,
	hold first &Bytes, length UInt?
) H2HeadValues {
	allowed := srv.body_allowed(box.status)
	date_val := if staged.contains("Date") {
		""
	} else {
		srv.date_value_str(slots, box.dcache_sec)
	}
	add_length := (
		allowed and box.is_head == 0 and not staged.contains("Content-Length")
	)
	wants_ct := (
		allowed and not first.is_empty() and not staged.contains("Content-Type")
	)
	ct_val := if wants_ct { http_detect_content_type(first) } else { "" }
	return H2HeadValues(
		date_val: date_val, ct_val: ct_val,
		content_len: if add_length { length } else { null }
	)
}

export fn flush_h2_first(
	box_ptr Ptr[srv.ServeEx], hold first &Bytes, length UInt?, end_now Bool
) Void! {
	var box = box_ptr.read()
	out := h2_out_of(box)
	if out == null { return error(resource_closed()) }
	if out.sp.read().reset != 0 { return error(Error("stream reset", kind: "EIO")) }

	var staged = headers()
	srv.swap_staged(out.slots, staged)

	vals := h2_head_values(box, out.slots, staged, first, length)
	head_only := (
		not srv.body_allowed(box.status) or box.is_head != 0
		or (end_now and first.is_empty())
	)
	head := H2Head(
		status: box.status, content_type: vals.ct_val.clone(),
		date: vals.date_val.clone(), nosniff: false, has_body: not head_only,
		content_len: vals.content_len
	)
	ok_sub := h2_submit_head(out.ng, out.sid, staged, head)
	srv.swap_staged(out.slots, staged)
	if not ok_sub { return error(Error("stream submit failed", kind: "EIO")) }

	box.response_started = 1
	h2_flush_writer(out.cptr)
	if not head_only { write_h2_body(box_ptr, first, end_now)? }
}

export fn send_h2_error(
	cptr Ptr[srv.H2Conn], var cache &srv.H2DateCache, stream_id, status Int,
	reason &String
) Void {
	ng := cptr.read().ng
	if ng == null { return }

	bb := f"{reason}\n".view_bytes()
	empty := headers()
	head := H2Head(
		status: status, content_type: "text/plain; charset=utf-8",
		date: srv.h2_date_value_str(cache), nosniff: true, has_body: true,
		content_len: bb.length()
	)
	ok_sub := h2_submit_head(ng, stream_id, empty, head)
	if not ok_sub { return }

	void h2_write_data(ng, stream_id, bb)
	h2_finish_out(ng, stream_id)
	h2_flush_writer(cptr)
}
