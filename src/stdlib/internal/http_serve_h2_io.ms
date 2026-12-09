// ms: allow_effect ffi

import (
	Bytes from "@std/bytes.ms",
	Ptr from "@std/c.ms",
	Error from "@std/core.ms",

	msrt_bytes_from_ptr from "@std/internal/c_bytes.ms",
	timed_out from "@std/internal/errors.ms",
	ms_serve_rt_conn_close,
	ms_serve_rt_conn_get,
	ms_serve_rt_conn_set,
	ms_serve_rt_conn_write_ptr,
	ms_serve_rt_token_park_at from "@std/internal/http.ms",
	H2Head,
	h2_consume,
	h2_finish_out,
	h2_send_next,
	h2_submit_head,
	h2_want_write,
	h2_window_available,
	h2_write_data from "@std/internal/http_h2.ms",
	H2ChunkNode, H2SendChunk, NgH2State from "@std/internal/http_h2_ffi.ms",
	h2_chunk_free from "@std/internal/http_h2_nodes.ms",
	HeaderStore,
	header_store_contains,
	header_store_new from "@std/internal/http_headers.ms",
	CONN_H2_HANDED,
	CONN_SET_H2_WRITER_PARKED,
	H2Conn,
	H2DateCache,
	H2Stream,
	MS_STATUS_OK,
	ServeEx,
	body_allowed,
	date_value_str,
	h2_date_value_str,
	serve_deadline_after,
	serve_token_post,
	swap_staged from "@std/internal/http_serve_types.ms",
	http_detect_content_type from "@std/internal/http_wire.ms",
)

export fn h2_flush_writer(cptr Ptr[H2Conn]) Void {
	c := cptr.read()
	ng := c.ng
	if ng != null and h2_want_write(ng) { serve_token_post(c.out_token) }
}

// Whether the writer has nothing left to do: the connection was handed off or the
// reader stopped.
fn writer_stopped(rc Ptr[Void], c H2Conn) Bool {
	return ms_serve_rt_conn_get(rc, CONN_H2_HANDED) != 0 or c.pump_dead != 0
}

// Writes one chunk of session output; closes the connection when that fails.
fn write_h2_chunk(rc Ptr[Void], c H2Conn, chunk H2SendChunk) Bool {
	dl := serve_deadline_after(c.write_timeout_ns)
	wst := ms_serve_rt_conn_write_ptr(rc, chunk.ptr, chunk.len, dl).to_int()
	if wst == MS_STATUS_OK { return true }

	ms_serve_rt_conn_close(rc)
	return false
}

export fn h2_writer_loop(raw Ptr[Void]) Void {
	cptr Ptr[H2Conn] := raw

	while true {
		c := cptr.read()
		rc := c.rt_conn
		ng := c.ng
		if rc == null or ng == null or writer_stopped(rc, c) { break }

		chunk := h2_send_next(ng)

		if not chunk.ok {
			ms_serve_rt_conn_close(rc)
			break
		}

		if chunk.len > 0 {
			if not write_h2_chunk(rc, c, chunk) { break }

			continue
		}

		if writer_stopped(rc, c) { break }

		ms_serve_rt_conn_set(rc, CONN_SET_H2_WRITER_PARKED, 1)
		void ms_serve_rt_token_park_at(c.out_token, -1)
		ms_serve_rt_conn_set(rc, CONN_SET_H2_WRITER_PARKED, 0)
	}

	var cw = cptr.read()
	cw.writer_done = 1
}

// The pieces of an exchange's HTTP/2 stream that writing needs.
export type H2Out {
	sp Ptr[H2Stream]
	cptr Ptr[H2Conn]
	ng Ptr[NgH2State]
	slots Ptr[Void]
	sid Int
}

// The stream, connection and session of the exchange, or null when any is gone.
fn h2_out_of(box ServeEx) H2Out? {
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
	pr := ms_serve_rt_token_park_at(token, deadline)
	if pr == 1 { return error(timed_out()) }
	if pr == 2 { return error(Error("cancelled", kind: "ECANCELED")) }
}

// The bytes of an inbox chunk from `pos`, `take` of them.
fn copy_h2_chunk(dp Ptr[UInt8]?, chunk_len, pos, take UInt) Bytes {
	if dp == null or take == 0 { return Bytes() }
	if pos == 0 { return msrt_bytes_from_ptr(dp.as_const(), take) }

	full := msrt_bytes_from_ptr(dp.as_const(), chunk_len)
	return full.view(pos, pos + take).clone()
}

// Moves the stream past `take` bytes of its first inbox chunk, freeing the chunk once
// it is used up, and gives the window back to the peer.
fn consume_h2_inbox(var s H2Stream, head Ptr[H2ChunkNode], take UInt) Void {
	ch := head.read()
	s.inbox_pos += take

	if s.inbox_pos >= ch.len {
		s.inbox_head = ch.next
		if s.inbox_head == null { s.inbox_tail = null }
		s.inbox_pos = 0
		h2_chunk_free(head)
	}

	cptr := s.conn
	if cptr == null { return }

	ng := cptr.read().ng
	if ng != null { h2_consume(ng, s.stream_id, take) }
	h2_flush_writer(cptr)
}

// Reads from the first inbox chunk of the stream.
fn pop_h2_chunk(
	box_ptr Ptr[ServeEx], sp Ptr[H2Stream], head Ptr[H2ChunkNode], has_max Bool,
	max UInt
) Bytes! {
	var box = box_ptr.read()
	var s = sp.read()
	ch := head.read()
	avail := ch.len - s.inbox_pos
	take := if has_max and max < avail { max } else { avail }
	max_body := box.max_body.to_uint64()

	if max_body != null {
		if box.body_read >= max_body or take > max_body - box.body_read {
			box.body_oversized = 1
			return error(Error("request body too large", kind: "EOVERFLOW"))
		}
	}

	out := copy_h2_chunk(ch.data, ch.len, s.inbox_pos, take)
	consume_h2_inbox(s, head, take)
	box.body_read += take
	return ok(out)
}

export fn read_h2_body(box_ptr Ptr[ServeEx], has_max Bool, max UInt) Bytes?! {
	box := box_ptr.read()
	sp := box.h2_stream
	if sp == null { return error(Error("closed", kind: "EBADF")) }

	while true {
		s := sp.read()
		head := s.inbox_head

		if head != null {
			chunk := pop_h2_chunk(box_ptr, sp, head, has_max, max)?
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
	box_ptr Ptr[ServeEx], o H2Out, hold data Bytes, sent UInt, end_now Bool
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

export fn write_h2_body(box_ptr Ptr[ServeEx], hold data Bytes, end_now Bool) Void! {
	box := box_ptr.read()
	out := h2_out_of(box)
	if out == null { return error(Error("closed", kind: "EBADF")) }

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
	has_cl Bool
}

// The values the response head adds on top of the staged headers.
fn h2_head_values(
	var box ServeEx, slots Ptr[Void], hold staged HeaderStore, hold first Bytes,
	length UInt?
) H2HeadValues {
	allowed := body_allowed(box.status)
	date_val := if header_store_contains(staged, "Date") {
		""
	} else {
		date_value_str(slots, box.dcache_sec)
	}
	has_cl := (
		allowed and length != null and box.is_head == 0
		and not header_store_contains(staged, "Content-Length")
	)
	wants_ct := (
		allowed and not first.is_empty()
		and not header_store_contains(staged, "Content-Type")
	)
	ct_val := if wants_ct { http_detect_content_type(first) } else { "" }
	return H2HeadValues(date_val: date_val, ct_val: ct_val, has_cl: has_cl)
}

export fn flush_h2_first(
	box_ptr Ptr[ServeEx], hold first Bytes, length UInt?, end_now Bool
) Void! {
	var box = box_ptr.read()
	out := h2_out_of(box)
	if out == null { return error(Error("closed", kind: "EBADF")) }
	if out.sp.read().reset != 0 { return error(Error("stream reset", kind: "EIO")) }

	var staged = header_store_new()
	swap_staged(out.slots, staged)

	vals := h2_head_values(box, out.slots, staged, first, length)
	head_only := (
		not body_allowed(box.status) or box.is_head != 0
		or (end_now and first.is_empty())
	)
	head := H2Head(
		status: box.status, content_type: vals.ct_val.clone(),
		date: vals.date_val.clone(), has_content_len: vals.has_cl,
		content_len: length or 0, nosniff: false, has_body: not head_only
	)
	ok_sub := h2_submit_head(out.ng, out.sid, staged, head)
	swap_staged(out.slots, staged)
	if not ok_sub { return error(Error("stream submit failed", kind: "EIO")) }

	box.response_started = 1
	h2_flush_writer(out.cptr)
	if not head_only { write_h2_body(box_ptr, first, end_now)? }
}

// A length returned by a C library as a signed int: negative values read as 0.
fn count_of(v Int) UInt {
	return v.to_uint64() or 0
}

export fn send_h2_error(
	cptr Ptr[H2Conn], var cache H2DateCache, stream_id, status Int, reason String
) Void {
	ng := cptr.read().ng
	if ng == null { return }

	bb := f"{reason}\n".view_bytes()
	empty := header_store_new()
	head := H2Head(
		status: status, content_type: "text/plain; charset=utf-8",
		date: h2_date_value_str(cache), has_content_len: true, content_len: bb.length(),
		nosniff: true, has_body: true
	)
	ok_sub := h2_submit_head(ng, stream_id, empty, head)
	if not ok_sub { return }

	void h2_write_data(ng, stream_id, bb)
	h2_finish_out(ng, stream_id)
	h2_flush_writer(cptr)
}
