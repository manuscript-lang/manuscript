// ms: allow_effect ffi

import (
	Bytes from "@std/bytes.ms",
	Ptr from "@std/c.ms",
	Error from "@std/core.ms",
	HttpHeaders, headers from "@std/net/http.ms",

	* as net_abi from "@std/internal/abi/net.ms",
	ms_h2_finish, ms_h2_inbox_len, ms_h2_read, ms_h2_submit_head, ms_h2_want_write,
	ms_h2_window_available, ms_h2_write_data,
	ms_serve_rt_conn_end from "@std/internal/abi/net.ms",
	MS_WAIT_CANCELLED, MS_WAIT_TIMEOUT, ms_task_cancel, ms_token_park,
	ms_token_park_at from "@std/internal/abi/runtime.ms",
	H2Session, MsH2Field from "@std/internal/abi/types.ms",
	count_of from "@std/internal/c/int.ms",
	ms_free from "@std/internal/c/memory.ms",
	h1_format_date from "@std/internal/http/h1_parse.ms",
	* as srv from "@std/internal/http/serve_types.ms",
	http_detect_content_type from "@std/internal/http/wire.ms",
	resource_closed, timed_out from "@std/internal/runtime/errors.ms",
	wall_clock_seconds from "@std/internal/time/clock.ms",
)

export type H2Head {
	status Int
	content_type, date String
	nosniff, has_body Bool
	content_len UInt?
}

fn add_field(var fields &List[MsH2Field], name &String, value Bytes) Void {
	fields.append(MsH2Field(name: name.to_bytes(), value: value))
}

fn head_fields(hdrs &HttpHeaders, head &H2Head) List[MsH2Field] {
	var fields List[MsH2Field] = []
	add_field(fields, ":status", f"{head.status}".to_bytes())
	if not head.content_type.is_empty() {
		add_field(fields, "content-type", head.content_type.to_bytes())
	}

	for name in hdrs.names() {
		lname := name.ascii_lower()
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

fn remove_h2_stream(cptr Ptr[srv.H2Conn], sp Ptr[srv.H2Stream]) Void {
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
	srv.serve_token_free(sp.read().token)
	ms_free(sp)
}

export fn close_h2_stream(cptr Ptr[srv.H2Conn], sp Ptr[srv.H2Stream]) Void {
	remove_h2_stream(cptr, sp)
	free_h2_stream(sp)
}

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

export fn signal_h2_stream(cptr Ptr[srv.H2Conn], stream_id Int, is_reset Bool) Void {
	found := find_h2_stream(cptr, stream_id)
	if found == null { return }

	var s = found.read()

	if is_reset { s.reset = 1 } else { s.end_in = 1 }

	srv.serve_token_post(s.token)
	if is_reset and s.task != 0 { ms_task_cancel(s.task) }
}

export fn h2_flush_writer(cptr Ptr[srv.H2Conn]) Void {
	c := cptr.read()
	ng := c.ng
	if ng != null and ms_h2_want_write(ng) { srv.serve_token_post(c.out_token) }
}

fn writer_stopped(rc Ptr[srv.ServeConn], c &srv.H2Conn) Bool {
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
			ms_serve_rt_conn_end(rc, true)
			break
		}

		if sent > 0 { continue }
		if writer_stopped(rc, c) { break }

		net_abi.ms_serve_rt_conn_set(rc, srv.CONN_SET_H2_WRITER_PARKED, 1)
		void ms_token_park(c.out_token, -1)
		net_abi.ms_serve_rt_conn_set(rc, srv.CONN_SET_H2_WRITER_PARKED, 0)
	}

	var cw = cptr.read()
	cw.writer_done = 1
}

type H2Out {
	sp Ptr[srv.H2Stream]
	cptr Ptr[srv.H2Conn]
	ng Ptr[H2Session]
	sid Int
}

fn h2_out_of(ex &srv.ServeEx) H2Out? {
	sp := ex.h2_stream
	if sp == null { return null }

	cptr := sp.read().conn
	if cptr == null { return null }

	ng := cptr.read().ng
	if ng == null { return null }

	return H2Out(sp: sp, cptr: cptr, ng: ng, sid: sp.read().stream_id)
}

fn park_h2(token UInt64, deadline Int) Void! {
	pr := ms_token_park_at(token, deadline)
	if (pr & MS_WAIT_CANCELLED) != 0 {
		return error(Error("cancelled", kind: "ECANCELED"))
	}
	if (pr & MS_WAIT_TIMEOUT) != 0 { return error(timed_out()) }
}

fn pop_h2_chunk(
	var ex &srv.ServeEx, sp Ptr[srv.H2Stream], ng Ptr[H2Session], max UInt?
) Bytes! {
	s := sp.read()
	avail := ms_h2_inbox_len(ng, s.stream_id)
	take := avail.min(max or avail)
	max_body := ex.max_body.to_uint64()

	if max_body != null and (ex.body_read >= max_body or take > max_body - ex.body_read) {
		ex.body_oversized = true
		return error(Error("request body too large", kind: "EOVERFLOW"))
	}

	out := ms_h2_read(ng, s.stream_id, take)
	cptr := s.conn
	if cptr != null { h2_flush_writer(cptr) }
	ex.body_read += take
	return ok(out)
}

export fn read_h2_body(var ex &srv.ServeEx, max UInt?) Bytes?! {
	sp := ex.h2_stream
	if sp == null { return error(resource_closed()) }

	while true {
		s := sp.read()
		cptr := s.conn

		if cptr != null {
			ng := cptr.read().ng
			if ng != null and ms_h2_inbox_len(ng, s.stream_id) > 0 {
				return ok(pop_h2_chunk(ex, sp, ng, max)?)
			}
		}

		if s.reset != 0 { return error(Error("stream reset", kind: "EIO")) }
		if s.end_in != 0 { return ok(null) }

		park_h2(s.token, ex.deadline_ns)?
	}
}

fn send_h2_window(
	var ex &srv.ServeEx, o &H2Out, hold data &Bytes, sent UInt, end_now Bool
) UInt! {
	s := o.sp.read()
	if s.reset != 0 { return error(Error("stream reset", kind: "EIO")) }

	win := count_of(ms_h2_window_available(o.ng, o.sid))

	if win == 0 {
		h2_flush_writer(o.cptr)
		park_h2(s.token, ex.deadline_ns)?
		return ok(0)
	}

	rem := data.length() - sent
	chunk := win.min(rem)
	if not ms_h2_write_data(o.ng, o.sid, data.view(sent, sent + chunk)) {
		return error(Error("stream write failed", kind: "EIO"))
	}

	ex.resp_written += chunk
	if chunk == rem and end_now { ms_h2_finish(o.ng, o.sid) }
	h2_flush_writer(o.cptr)
	return ok(chunk)
}

export fn write_h2_body(var ex &srv.ServeEx, hold data &Bytes, end_now Bool) Void! {
	out := h2_out_of(ex)
	if out == null { return error(resource_closed()) }

	if ex.is_head or data.is_empty() {
		if end_now {
			ms_h2_finish(out.ng, out.sid)
			h2_flush_writer(out.cptr)
		}

		return ok()
	}

	var sent UInt = 0
	while sent < data.length() {
		sent += send_h2_window(ex, out, data, sent, end_now)?
	}
}

fn h2_auto_content_type(allowed Bool, staged &HttpHeaders, first &Bytes) String {
	if allowed and not first.is_empty() and not staged.contains("Content-Type") {
		return http_detect_content_type(first)
	}
	return ""
}

fn build_h2_head(
	var ex &srv.ServeEx, hold first &Bytes, length UInt?, end_now Bool
) H2Head {
	allowed := srv.body_allowed(ex.status)
	date_val := if ex.staged_hdrs.contains(
		"Date"
	) { "" } else { srv.date_value_str(ex) }
	add_length := (
		allowed and not ex.is_head and not ex.staged_hdrs.contains("Content-Length")
	)
	head_only := not allowed or ex.is_head or (end_now and first.is_empty())
	return H2Head(
		status: ex.status,
		content_type: h2_auto_content_type(allowed, ex.staged_hdrs, first),
		date: date_val, nosniff: false, has_body: not head_only,
		content_len: if add_length { length } else { null }
	)
}

export fn flush_h2_first(
	var ex &srv.ServeEx, hold first &Bytes, length UInt?, end_now Bool
) Void! {
	out := h2_out_of(ex)
	if out == null { return error(resource_closed()) }
	if out.sp.read().reset != 0 { return error(Error("stream reset", kind: "EIO")) }

	head := build_h2_head(ex, first, length, end_now)
	if not ms_h2_submit_head(
		out.ng, out.sid, head_fields(ex.staged_hdrs, head), head.has_body
	) {
		return error(Error("stream submit failed", kind: "EIO"))
	}

	ex.response_started = true
	h2_flush_writer(out.cptr)
	if head.has_body { write_h2_body(ex, first, end_now)? }
}

export fn send_h2_error(
	cptr Ptr[srv.H2Conn], stream_id, status Int, reason &String
) Void {
	ng := cptr.read().ng
	if ng == null { return }

	bb := f"{reason}\n".view_bytes()
	date := h1_format_date(wall_clock_seconds()).view(6, 35).decode_utf8() or ""
	head := H2Head(
		status: status, content_type: "text/plain; charset=utf-8", date: date,
		nosniff: true, has_body: true, content_len: bb.length()
	)
	if not ms_h2_submit_head(ng, stream_id, head_fields(headers(), head), true) {
		return
	}

	void ms_h2_write_data(ng, stream_id, bb)
	ms_h2_finish(ng, stream_id)
	h2_flush_writer(cptr)
}
