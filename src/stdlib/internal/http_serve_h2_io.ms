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
	h2_chunk_free,
	h2_consume,
	h2_finish_out,
	h2_send_next,
	h2_submit_head,
	h2_want_write,
	h2_window_available,
	h2_write_data from "@std/internal/http_h2.ms",
	header_store_contains, header_store_new from "@std/internal/http_headers.ms",
	CONN_H2_HANDED,
	CONN_SET_H2_WRITER_PARKED,
	H2Conn,
	MS_STATUS_OK,
	SLOT_STAGED_BLOB,
	SLOT_STAGED_GROUPS,
	SLOT_STAGED_VALS,
	ServeEx,
	body_allowed,
	date_value_str,
	h2_date_value_str,
	serve_deadline_after,
	serve_token_post,
	swap_hdrs from "@std/internal/http_serve_types.ms",
	http_detect_content_type from "@std/internal/http_wire.ms",
)

export fn h2_flush_writer(cptr Ptr[H2Conn]) Void {
	c := cptr.read()
	ng := c.ng
	if ng != null and h2_want_write(ng) { serve_token_post(c.out_token) }
}

export fn h2_writer_loop(raw Ptr[Void]) Void {
	cptr Ptr[H2Conn] := raw

	while true {
		c := cptr.read()
		rc := c.rt_conn
		ng := c.ng
		if rc == null or ng == null { break }
		if ms_serve_rt_conn_get(rc, CONN_H2_HANDED) != 0 or c.pump_dead != 0 {
			break
		}

		chunk := h2_send_next(ng)

		if not chunk.ok or chunk.len < 0 {
			ms_serve_rt_conn_close(rc)
			break
		}

		if chunk.len > 0 {
			dl := serve_deadline_after(c.write_timeout_ns)
			wst := ms_serve_rt_conn_write_ptr(rc, chunk.ptr, chunk.len, dl).to_int()

			if wst != MS_STATUS_OK {
				ms_serve_rt_conn_close(rc)
				break
			}

			continue
		}

		if c.pump_dead != 0 or ms_serve_rt_conn_get(rc, CONN_H2_HANDED) != 0 {
			break
		}

		ms_serve_rt_conn_set(rc, CONN_SET_H2_WRITER_PARKED, 1)
		void ms_serve_rt_token_park_at(c.out_token, -1)
		ms_serve_rt_conn_set(rc, CONN_SET_H2_WRITER_PARKED, 0)
	}

	var cw = cptr.read()
	cw.writer_done = 1
}

export fn read_h2_body(box_ptr Ptr[ServeEx], has_max Bool, max Int) Bytes?! {
	var box = box_ptr.read()
	sp := box.h2_stream
	if sp == null { return error(Error("closed", kind: "EBADF")) }

	while true {
		var s = sp.read()
		head := s.inbox_head

		if head != null {
			ch := head.read()
			avail := ch.len - s.inbox_pos
			take := if has_max and max < avail { max } else { avail }

			if box.max_body >= 0 {
				rem := box.max_body - box.body_read

				if rem <= 0 or take > rem {
					box.body_oversized = 1
					return error(Error("request body too large", kind: "EOVERFLOW"))
				}
			}

			var out = Bytes()
			dp := ch.data

			if dp != null and take > 0 {
				if s.inbox_pos == 0 {
					out = msrt_bytes_from_ptr(dp.as_const(), take)
				} else {
					full := msrt_bytes_from_ptr(dp.as_const(), ch.len)
					out = full.view(s.inbox_pos, s.inbox_pos + take).clone()
				}
			}

			s.inbox_pos += take

			if s.inbox_pos >= ch.len {
				s.inbox_head = ch.next
				if s.inbox_head == null { s.inbox_tail = null }
				s.inbox_pos = 0
				h2_chunk_free(head)
			}

			cptr := s.conn

			if cptr != null {
				ng := cptr.read().ng
				if ng != null { h2_consume(ng, s.stream_id, take) }
				h2_flush_writer(cptr)
			}

			box.body_read += take
			return ok(out)
		}

		if s.reset != 0 { return error(Error("stream reset", kind: "EIO")) }
		if s.end_in != 0 { return ok(null) }

		pr := ms_serve_rt_token_park_at(s.token, box.deadline_ns)
		if pr == 1 { return error(timed_out()) }
		if pr == 2 { return error(Error("cancelled", kind: "ECANCELED")) }
	}
}

export fn write_h2_body(
	box_ptr Ptr[ServeEx], hold data Bytes, total_len Int, end_now Bool
) Void! {
	var box = box_ptr.read()
	sp := box.h2_stream
	if sp == null { return error(Error("closed", kind: "EBADF")) }

	s0 := sp.read()
	cptr := s0.conn
	if cptr == null { return error(Error("closed", kind: "EBADF")) }

	st := cptr.read().ng
	if st == null { return error(Error("closed", kind: "EBADF")) }

	sid := s0.stream_id

	if box.is_head != 0 or total_len <= 0 {
		if end_now {
			h2_finish_out(st, sid)
			h2_flush_writer(cptr)
		}

		return ok()
	}

	var sent = 0

	while sent < total_len {
		s := sp.read()
		if s.reset != 0 { return error(Error("stream reset", kind: "EIO")) }

		win := h2_window_available(st, sid)

		if win > 0 {
			rem := total_len - sent
			chunk := if win < rem { win } else { rem }
			if not h2_write_data(st, sid, data.view(sent, sent + chunk)) {
				return error(Error("stream write failed", kind: "EIO"))
			}

			sent += chunk
			box.resp_written += chunk
			if sent == total_len and end_now { h2_finish_out(st, sid) }
			h2_flush_writer(cptr)
			if sent == total_len { return ok() }
		} else {
			h2_flush_writer(cptr)

			pr := ms_serve_rt_token_park_at(s.token, box.deadline_ns)
			if pr == 1 {
				return error(timed_out())
			}
			if pr == 2 { return error(Error("cancelled", kind: "ECANCELED")) }
		}
	}
}

export fn flush_h2_first(
	box_ptr Ptr[ServeEx], hold first Bytes, first_len, length Int, end_now Bool
) Void! {
	var box = box_ptr.read()
	sp := box.h2_stream
	slots := box.slots
	if sp == null or slots == null { return error(Error("closed", kind: "EBADF")) }

	s := sp.read()
	if s.reset != 0 { return error(Error("stream reset", kind: "EIO")) }

	cptr := s.conn
	if cptr == null { return error(Error("closed", kind: "EBADF")) }

	ng := cptr.read().ng
	if ng == null { return error(Error("closed", kind: "EBADF")) }

	var staged = header_store_new()
	swap_hdrs(slots, SLOT_STAGED_BLOB, SLOT_STAGED_GROUPS, SLOT_STAGED_VALS, staged)

	allowed := body_allowed(box.status)
	date_val := if not header_store_contains(staged, "Date") {
		date_value_str(slots, box.dcache_sec)
	} else {
		""
	}
	has_cl := (
		allowed and length >= 0 and box.is_head == 0
		and not header_store_contains(staged, "Content-Length")
	)
	ct_val := if (
		allowed and first_len > 0 and not header_store_contains(staged, "Content-Type")
	) {
		http_detect_content_type(first)
	} else {
		""
	}
	end_headers_only := (
		not allowed or box.is_head != 0 or (end_now and first_len == 0)
	)
	has_body := not end_headers_only
	ok_sub := h2_submit_head(
		ng, s.stream_id, box.status, staged, true, ct_val, date_val, has_cl, length,
		false, has_body
	)
	swap_hdrs(slots, SLOT_STAGED_BLOB, SLOT_STAGED_GROUPS, SLOT_STAGED_VALS, staged)
	if not ok_sub { return error(Error("stream submit failed", kind: "EIO")) }

	box.response_started = 1
	h2_flush_writer(cptr)

	if has_body {
		write_h2_body(box_ptr, first, first_len, end_now)?
	} else if end_now and not end_headers_only {
		h2_finish_out(ng, s.stream_id)
		h2_flush_writer(cptr)
	}
}

export fn send_h2_error(
	cptr Ptr[H2Conn], var sec Int64, var cached String, stream_id, status Int,
	reason String
) Void {
	ng := cptr.read().ng
	if ng == null { return }

	body := f"{reason}\n"
	bb := body.view_bytes()
	dval := h2_date_value_str(sec, cached)
	empty := header_store_new()
	ok_sub := h2_submit_head(
		ng, stream_id, status, empty, false, "text/plain; charset=utf-8", dval, true,
		bb.length(), true, true
	)

	if ok_sub {
		void h2_write_data(ng, stream_id, bb)
		h2_finish_out(ng, stream_id)
		h2_flush_writer(cptr)
	}
}
