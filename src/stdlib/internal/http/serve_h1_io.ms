// ms: allow_effect ffi

import (
	Bytes, BytesBuilder from "@std/bytes.ms",
	Ptr, bytes_ptr from "@std/c.ms",
	Error from "@std/core.ms",
	HttpHeaders, headers from "@std/net/http.ms",

	ms_serve_rt_conn_consume, ms_serve_rt_conn_fill, ms_serve_rt_conn_get,
	ms_serve_rt_conn_write_ptr, msrt_serve_slot_swap, msstd_net_handle_close,
	msstd_serve_rt_conn_take_hijacked,
	msstd_serve_rt_conn_unread from "@std/internal/abi/net.ms",
	MS_STATUS_NONE, MS_STATUS_OK from "@std/internal/abi/status.ms",
	H1BodyDecoder, H1_BODY_CHUNKED, H1_BODY_LENGTH, H1_BODY_NONE, H1_DEC_DONE,
	h1_body_feed, h1_body_is_done from "@std/internal/http/h1_body.ms",
	h1_write_chunk, h1_write_header_line, h1_write_header_number, h1_write_header_str,
	h1_write_status_line from "@std/internal/http/h1_parse.ms",
	CONN_IS_CLOSING, CONN_UNREAD_LEN, DRAIN_LIMIT, SLOT_DECODED, SLOT_DEC_LINE,
	SLOT_OUT_BUF, ServeConn, ServeEx, ServeSlots, append_cached_date, body_allowed,
	conn_shutdown_write, error_plan, load_dec, serve_addr_to_int, serve_deadline_after,
	serve_drain_peer, status_to_error, swap_dec, swap_staged,
	write_out from "@std/internal/http/serve_types.ms",
	http_detect_content_type from "@std/internal/http/wire.ms",
	NativeHandle from "@std/internal/net/net.ms",
	resource_closed from "@std/internal/runtime/errors.ms",
)

// Writes each header in insertion order, one line per value.
fn write_h1_headers(var out &BytesBuilder, hold fields &HttpHeaders) Void {
	for name in fields.names() {
		for value in fields.get_all_bytes(name) or [] {
			h1_write_header_line(out, name.view_bytes(), value)
		}
	}
}

fn send_100_continue(box_ptr Ptr[ServeEx]) Void! {
	var box = box_ptr.read()
	if (box.expect_continue == 0 or box.continue_sent != 0 or box.response_started != 0) {
		return ok()
	}

	box.continue_sent = 1

	rc := box.rt_conn

	if rc != null {
		msg := "HTTP/1.1 100 Continue\r\n\r\n".view_bytes()
		st := ms_serve_rt_conn_write_ptr(
			rc, bytes_ptr(msg), msg.length(), box.deadline_ns
		).to_int()
		if st != MS_STATUS_OK { return error(status_to_error(st)) }
	}
}

fn feed_h1_input(box_ptr Ptr[ServeEx]) Bool {
	var box = box_ptr.read()
	rc := box.rt_conn
	slots := box.slots
	if rc == null or slots == null { return false }

	in_len := ms_serve_rt_conn_get(rc, CONN_UNREAD_LEN)
	if in_len <= 0 { return true }

	var dec = load_dec(box, slots)
	var decoded = BytesBuilder()
	msrt_serve_slot_swap(slots, SLOT_DECODED, decoded)

	unread := msstd_serve_rt_conn_unread(rc)
	res := h1_body_feed(dec, unread, decoded)
	ms_serve_rt_conn_consume(rc, res.used)

	avail := decoded.length() - box.decoded_pos
	msrt_serve_slot_swap(slots, SLOT_DECODED, decoded)
	swap_dec(box, slots, dec)

	if not res.ok {
		box.body_bad = 1
		return false
	}

	max_body := box.max_body.to_uint64()

	if max_body != null and (box.body_read + avail) > max_body {
		box.body_oversized = 1
		return false
	}

	return true
}

fn pop_decoded(box_ptr Ptr[ServeEx], has_max Bool, max UInt) Bytes {
	var box = box_ptr.read()
	slots := box.slots
	if slots == null { return Bytes() }

	var decoded = BytesBuilder()
	msrt_serve_slot_swap(slots, SLOT_DECODED, decoded)

	dlen := decoded.length()
	avail := dlen - box.decoded_pos
	take := if has_max and max < avail { max } else { avail }
	out := if take > 0 {
		decoded.view(box.decoded_pos, box.decoded_pos + take).clone()
	} else {
		Bytes()
	}
	box.decoded_pos += take
	box.body_read += take

	if box.decoded_pos >= dlen {
		decoded.clear()
		box.decoded_pos = 0
	}

	msrt_serve_slot_swap(slots, SLOT_DECODED, decoded)
	return out
}

// Whether decoded body bytes are waiting to be read.
fn has_decoded(hold box &ServeEx, slots Ptr[ServeSlots]) Bool {
	var decoded = BytesBuilder()
	msrt_serve_slot_swap(slots, SLOT_DECODED, decoded)

	waiting := box.decoded_pos < decoded.length()
	msrt_serve_slot_swap(slots, SLOT_DECODED, decoded)
	return waiting
}

fn body_is_finished(hold box &ServeEx, slots Ptr[ServeSlots]) Bool {
	var dec = load_dec(box, slots)
	done := h1_body_is_done(dec)
	msrt_serve_slot_swap(slots, SLOT_DEC_LINE, dec.line)
	return done
}

// What a look at the request body found: bytes to hand out, the end of the body, or
// nothing yet.
enum H1Poll {
	Pending
	Data(bytes Bytes)
	Finished
}

fn poll_h1_body(
	box_ptr Ptr[ServeEx], slots Ptr[ServeSlots], has_max Bool, max UInt
) H1Poll {
	box := box_ptr.read()
	if has_decoded(box, slots) {
		return H1Poll.Data(pop_decoded(box_ptr, has_max, max))
	}

	return if body_is_finished(box, slots) { H1Poll.Finished } else { H1Poll.Pending }
}

fn feed_error(box_ptr Ptr[ServeEx]) Error {
	if box_ptr.read().body_oversized != 0 {
		return Error("request body too large", kind: "EOVERFLOW")
	}
	return Error("malformed request body", kind: "EINVAL")
}

// Reads more of the request from the connection. Returns false when the body ended
// with the connection.
fn fill_h1_body(box_ptr Ptr[ServeEx], slots Ptr[ServeSlots]) Bool! {
	box := box_ptr.read()
	rc := box.rt_conn
	if rc == null { return ok(false) }

	st := ms_serve_rt_conn_fill(rc, box.deadline_ns).to_int()
	if st == MS_STATUS_OK { return ok(true) }
	if st != MS_STATUS_NONE { return error(status_to_error(st)) }

	sized := box.dec_mode == H1_BODY_LENGTH or box.dec_mode == H1_BODY_CHUNKED
	if sized and not body_is_finished(box, slots) {
		return error(Error("unexpected EOF", kind: "EINVAL"))
	}

	return ok(false)
}

fn is_pending(poll &H1Poll) Bool {
	return match poll {
		Pending => true
		_ => false
	}
}

// The bytes a poll found, or null when the body ended.
fn poll_bytes(poll H1Poll) Bytes? {
	return match poll {
		Data(bytes) => bytes
		_ => null
	}
}

export fn read_h1_body(box_ptr Ptr[ServeEx], has_max Bool, max UInt) Bytes?! {
	send_100_continue(box_ptr)?

	while true {
		slots := box_ptr.read().slots
		if slots == null { return ok(null) }

		before := poll_h1_body(box_ptr, slots, has_max, max)
		if not is_pending(before) { return ok(poll_bytes(before)) }
		if not feed_h1_input(box_ptr) { return error(feed_error(box_ptr)) }

		after := poll_h1_body(box_ptr, slots, has_max, max)
		if not is_pending(after) { return ok(poll_bytes(after)) }
		if not fill_h1_body(box_ptr, slots)? { return ok(null) }
	}
}

// Writes the headers that tell how long the body is and what it holds.
fn put_h1_content_headers(
	var out &BytesBuilder, hold staged &HttpHeaders, hold first &Bytes, length UInt?
) Void {
	if length != null and not staged.contains("Content-Length") {
		h1_write_header_number(out, "Content-Length", length)
	}
	if not first.is_empty() and not staged.contains("Content-Type") {
		h1_write_header_str(out, "Content-Type", http_detect_content_type(first))
	}
}

// Writes the headers after the date, up to the empty line ending the head. Returns
// whether the body is chunked.
fn put_h1_head(
	var out &BytesBuilder, box &ServeEx, hold staged &HttpHeaders, hold first &Bytes,
	length UInt?
) Bool {
	allowed := body_allowed(box.status)
	chunked := allowed and length == null and box.is_head == 0
	if allowed { put_h1_content_headers(out, staged, first, length) }
	if box.keep_alive == 0 { h1_write_header_str(out, "Connection", "close") }
	if chunked { h1_write_header_str(out, "Transfer-Encoding", "chunked") }
	write_h1_headers(out, staged)
	out.append_bytes("\r\n".view_bytes())
	return chunked
}

export fn flush_h1_first(box_ptr Ptr[ServeEx], hold first &Bytes, length UInt?) Void! {
	var box = box_ptr.read()
	slots := box.slots
	if box.response_started != 0 or slots == null { return ok() }

	var out_buf = BytesBuilder()
	msrt_serve_slot_swap(slots, SLOT_OUT_BUF, out_buf)
	out_buf.clear()

	var staged = headers()
	swap_staged(slots, staged)
	h1_write_status_line(out_buf, box.status)
	if not staged.contains("Date") {
		append_cached_date(slots, box.dcache_sec, out_buf)
	}

	chunked := put_h1_head(out_buf, box, staged, first, length)
	swap_staged(slots, staged)

	if body_allowed(box.status) and not first.is_empty() and box.is_head == 0 {
		if chunked {
			h1_write_chunk(out_buf, first)
		} else {
			out_buf.append_bytes(first)
		}

		box.resp_written += first.length()
	}

	box.response_started = 1
	box.chunked_out = if chunked { 1 } else { 0 }

	write_err := write_out(box.rt_conn, out_buf, box.deadline_ns)
	msrt_serve_slot_swap(slots, SLOT_OUT_BUF, out_buf)
	if write_err != MS_STATUS_OK { return error(status_to_error(write_err)) }
}

// Writes a plain-text error response; returns whether it was written.
export fn try_write_h1_error(
	ex_ptr Ptr[ServeEx], status Int, reason &String, close Bool
) Bool {
	var bx = ex_ptr.read()
	slots := bx.slots
	if slots == null { return false }

	rb := reason.view_bytes()
	var out_buf = BytesBuilder()
	msrt_serve_slot_swap(slots, SLOT_OUT_BUF, out_buf)
	out_buf.clear()
	h1_write_status_line(out_buf, status)
	append_cached_date(slots, bx.dcache_sec, out_buf)
	h1_write_header_number(out_buf, "Content-Length", rb.length() + 1)
	h1_write_header_str(out_buf, "Content-Type", "text/plain; charset=utf-8")
	h1_write_header_str(out_buf, "X-Content-Type-Options", "nosniff")
	if close { h1_write_header_str(out_buf, "Connection", "close") }
	out_buf.append_bytes("\r\n".view_bytes())
	out_buf.append_bytes(rb)
	out_buf.append(b'\n')

	st := write_out(bx.rt_conn, out_buf, -1)
	msrt_serve_slot_swap(slots, SLOT_OUT_BUF, out_buf)
	return st == MS_STATUS_OK
}

// Writes `data` as the next part of the response body.
export fn write_h1_body(box_ptr Ptr[ServeEx], hold data &Bytes) Void! {
	var box = box_ptr.read()
	slots := box.slots
	if slots == null { return error(resource_closed()) }
	if box.response_started == 0 { return flush_h1_first(box_ptr, data, null) }
	if data.is_empty() { return ok() }

	var out_buf = BytesBuilder()
	msrt_serve_slot_swap(slots, SLOT_OUT_BUF, out_buf)
	out_buf.clear()

	if box.chunked_out != 0 {
		h1_write_chunk(out_buf, data)
	} else {
		out_buf.append_bytes(data)
	}

	box.resp_written += data.length()

	write_err := write_out(box.rt_conn, out_buf, box.deadline_ns)
	msrt_serve_slot_swap(slots, SLOT_OUT_BUF, out_buf)
	if write_err != MS_STATUS_OK { return error(status_to_error(write_err)) }
}

// Closes the connection a handler took over, once the request is done with it.
fn close_hijacked(conn Ptr[ServeConn]) Void {
	hij := msstd_serve_rt_conn_take_hijacked(serve_addr_to_int(conn.address()))
	if not hij.is_ok() { return }

	hc := hij.get()

	if hc != null {
		h := NativeHandle(raw: hc)
		msstd_net_handle_close(h.raw)
	}
}

// Drops the decoded body bytes nobody read.
fn clear_decoded(slots Ptr[ServeSlots]) Void {
	var decoded = BytesBuilder()
	msrt_serve_slot_swap(slots, SLOT_DECODED, decoded)
	decoded.clear()
	msrt_serve_slot_swap(slots, SLOT_DECODED, decoded)
}

// Whether the whole request body has been decoded.
fn body_complete(box &ServeEx) Bool {
	if box.dec_mode == H1_BODY_LENGTH { return box.dec_remaining == 0 }
	return box.dec_mode == H1_BODY_CHUNKED and box.dec_state == H1_DEC_DONE
}

// Feeds what the connection has buffered to the decoder, then waits for more. Returns
// the body bytes dropped, or null when the body is malformed or the wait failed.
fn drain_round(
	conn Ptr[ServeConn], deadline Int, var dec &H1BodyDecoder, var decoded &BytesBuilder
) UInt? {
	var dropped UInt = 0

	if ms_serve_rt_conn_get(conn, CONN_UNREAD_LEN) > 0 {
		fres := h1_body_feed(dec, msstd_serve_rt_conn_unread(conn), decoded)
		ms_serve_rt_conn_consume(conn, fres.used)
		dropped = decoded.length()
		decoded.clear()
		if not fres.ok { return null }
		if h1_body_is_done(dec) { return dropped }
	}

	if ms_serve_rt_conn_fill(conn, deadline).to_int() != MS_STATUS_OK {
		return null
	}

	return dropped
}

// Reads and drops the rest of a request body that the handler left unread.
fn drain_h1_stream(
	box_ptr Ptr[ServeEx], conn Ptr[ServeConn], slots Ptr[ServeSlots]
) Bool {
	var box = box_ptr.read()
	var dec = load_dec(box, slots)
	var decoded = BytesBuilder()
	msrt_serve_slot_swap(slots, SLOT_DECODED, decoded)
	decoded.clear()
	box.decoded_pos = 0

	var drained UInt = 0
	var done = h1_body_is_done(dec)
	var failed = false

	while not done and not failed and drained < DRAIN_LIMIT {
		n := drain_round(conn, box.deadline_ns, dec, decoded)

		if n == null {
			failed = true
		} else {
			drained += n
		}

		done = h1_body_is_done(dec)
	}

	msrt_serve_slot_swap(slots, SLOT_DECODED, decoded)
	swap_dec(box, slots, dec)
	return done and not failed
}

// Finishes reading the request body so the connection can serve the next request.
// Returns false when the body is malformed, too long, or cut off.
fn drain_h1_body(
	box_ptr Ptr[ServeEx], conn Ptr[ServeConn], slots Ptr[ServeSlots]
) Bool {
	box := box_ptr.read()
	if box.body_bad != 0 { return false }
	if box.dec_mode == H1_BODY_NONE { return true }

	if body_complete(box) {
		if box.decoded_pos != 0 { clear_decoded(slots) }
		return true
	}

	return drain_h1_stream(box_ptr, conn, slots)
}

// The response was sent in full: keep the connection when the request body is drained
// and neither side asked to close.
fn finish_started(
	ex_ptr Ptr[ServeEx], conn Ptr[ServeConn], slots Ptr[ServeSlots]
) Bool {
	if not drain_h1_body(ex_ptr, conn, slots) {
		serve_drain_peer(conn)
		return false
	}

	closing := ms_serve_rt_conn_get(conn, CONN_IS_CLOSING) != 0

	if ex_ptr.read().keep_alive == 0 or closing {
		conn_shutdown_write(conn)
		return false
	}

	return true
}

// The handler failed or ran out of time: answer with an error when nothing was sent.
fn finish_failed(
	ex_ptr Ptr[ServeEx], conn Ptr[ServeConn], slots Ptr[ServeSlots], timed Bool
) Bool {
	box := ex_ptr.read()

	if box.response_started != 0 {
		conn_shutdown_write(conn)
		return false
	}

	plan := error_plan(box, timed)
	keeps_alive := box.keep_alive != 0
	drained := not plan.force_close and drain_h1_body(ex_ptr, conn, slots)
	var close_conn = (
		plan.force_close or not drained or not keeps_alive
		or ms_serve_rt_conn_get(conn, CONN_IS_CLOSING) != 0
	)
	wrote := try_write_h1_error(ex_ptr, plan.status, plan.reason, close_conn)
	if not wrote { return false }
	if not close_conn and ms_serve_rt_conn_get(conn, CONN_IS_CLOSING) == 0 {
		return true
	}

	if drained {
		conn_shutdown_write(conn)
	} else {
		serve_drain_peer(conn)
	}

	return false
}

// Sends the empty response of a handler that returned without answering. Returns
// whether the write worked.
fn flush_empty_response(ex_ptr Ptr[ServeEx], slots Ptr[ServeSlots]) Bool {
	var box = ex_ptr.read()
	var length UInt? = 0

	if box.headers_sent == 0 {
		box.status = 204
		box.headers_sent = 1

		var staged = headers()
		swap_staged(slots, staged)
		length = null
	}

	return not flush_h1_first(ex_ptr, Bytes(), length).is_error()
}

// Ends a chunked response. Returns whether the write worked.
fn write_last_chunk(box &ServeEx, conn Ptr[ServeConn]) Bool {
	end_chunk := "0\r\n\r\n".view_bytes()
	st := ms_serve_rt_conn_write_ptr(
		conn, bytes_ptr(end_chunk), end_chunk.length(), box.deadline_ns
	).to_int()
	return st == MS_STATUS_OK
}

// The handler returned normally: complete the response and decide on the connection.
fn finish_completed(
	ex_ptr Ptr[ServeEx], conn Ptr[ServeConn], slots Ptr[ServeSlots]
) Bool {
	box := ex_ptr.read()
	keeps_alive := box.keep_alive != 0
	var ok_open = true

	if box.response_started == 0 {
		ok_open = flush_empty_response(ex_ptr, slots)
	} else if box.chunked_out != 0 {
		ok_open = write_last_chunk(box, conn)
	}

	drained := drain_h1_body(ex_ptr, conn, slots)
	closing := ms_serve_rt_conn_get(conn, CONN_IS_CLOSING) != 0
	if ok_open and drained and keeps_alive and not closing { return true }

	if ok_open and drained {
		conn_shutdown_write(conn)
	} else if ok_open {
		serve_drain_peer(conn)
	}

	return false
}

// Closes a connection whose request upgraded or whose upgrade was rejected.
fn finish_upgrade(conn Ptr[ServeConn], hijacked Bool) Void {
	if hijacked {
		close_hijacked(conn)
		return
	}

	conn_shutdown_write(conn)
}

// Finishes a request that neither upgraded nor was rejected.
fn finish_h1_ordinary(
	ex_ptr Ptr[ServeEx], conn Ptr[ServeConn], slots Ptr[ServeSlots], failure Int
) Bool {
	fast := ex_ptr.read()
	late := fast.deadline_ns >= 0 and serve_deadline_after(0) > fast.deadline_ns
	if failure != 0 or late {
		return finish_failed(ex_ptr, conn, slots, late or failure == 3)
	}
	if fast.response_started != 0 and fast.chunked_out == 0 {
		return finish_started(ex_ptr, conn, slots)
	}

	return finish_completed(ex_ptr, conn, slots)
}

// Finishes the request after the handler returned with `failure` (0 when it did not
// fail). Returns whether the connection can serve another request.
export fn finish_h1_request(ex_ptr Ptr[ServeEx], failure Int) Bool {
	fast := ex_ptr.read()
	conn := fast.rt_conn
	slots := fast.slots
	if conn == null or slots == null { return false }

	if fast.upgraded != 0 or fast.upgrade_rejected != 0 {
		finish_upgrade(conn, fast.upgraded != 0)
		return false
	}

	return finish_h1_ordinary(ex_ptr, conn, slots, failure)
}
