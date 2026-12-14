// ms: allow_effect ffi

import (
	Bytes, BytesBuilder from "@std/bytes.ms",
	Ptr, bytes_ptr from "@std/c.ms",
	Error from "@std/core.ms",
	HttpHeaders, headers from "@std/net/http.ms",

	ms_serve_rt_conn_consume, ms_serve_rt_conn_end, ms_serve_rt_conn_fill,
	ms_serve_rt_conn_get, ms_serve_rt_conn_write_ptr, msstd_net_handle_close,
	msstd_serve_rt_conn_take_hijacked,
	msstd_serve_rt_conn_unread from "@std/internal/abi/net.ms",
	MS_STATUS_NONE, MS_STATUS_OK from "@std/internal/abi/status.ms",
	H1BodyDecoder, H1_BODY_CHUNKED, H1_BODY_LENGTH, H1_BODY_NONE, h1_body_feed,
	h1_body_is_done from "@std/internal/http/h1_body.ms",
	h1_write_chunk, h1_write_header_line, h1_write_header_number, h1_write_header_str,
	h1_write_status_line from "@std/internal/http/h1_parse.ms",
	CONN_IS_CLOSING, CONN_UNREAD_LEN, DRAIN_LIMIT, ServeConn, ServeEx,
	append_cached_date, body_allowed, error_plan, serve_addr_to_int,
	serve_deadline_after, serve_drain_peer, status_to_error,
	write_out from "@std/internal/http/serve_types.ms",
	http_detect_content_type from "@std/internal/http/wire.ms",
	NativeHandle from "@std/internal/net/net.ms",
)

fn write_h1_headers(var out &BytesBuilder, hold fields &HttpHeaders) Void {
	for name in fields.names() {
		for value in fields.get_all_bytes(name) or [] {
			h1_write_header_line(out, name.view_bytes(), value)
		}
	}
}

fn send_100_continue(var ex &ServeEx) Void! {
	if not ex.expect_continue or ex.continue_sent or ex.response_started {
		return ok()
	}

	ex.continue_sent = true

	rc := ex.rt_conn

	if rc != null {
		msg := "HTTP/1.1 100 Continue\r\n\r\n".view_bytes()
		st := ms_serve_rt_conn_write_ptr(
			rc, bytes_ptr(msg), msg.length(), ex.deadline_ns
		).to_int()
		if st != MS_STATUS_OK { return error(status_to_error(st)) }
	}
}

fn feed_h1_input(var ex &ServeEx) Bool {
	rc := ex.rt_conn
	if rc == null { return false }
	if ms_serve_rt_conn_get(rc, CONN_UNREAD_LEN) <= 0 { return true }

	res := h1_body_feed(ex.dec, msstd_serve_rt_conn_unread(rc), ex.decoded)
	ms_serve_rt_conn_consume(rc, res.used)

	if not res.ok {
		ex.body_bad = true
		return false
	}

	avail := ex.decoded.length() - ex.decoded_pos
	max_body := ex.max_body.to_uint64()

	if max_body != null and (ex.body_read + avail) > max_body {
		ex.body_oversized = true
		return false
	}

	return true
}

fn pop_decoded(var ex &ServeEx, max UInt?) Bytes {
	dlen := ex.decoded.length()
	avail := dlen - ex.decoded_pos
	take := avail.min(max or avail)
	out := if take > 0 {
		ex.decoded.view(ex.decoded_pos, ex.decoded_pos + take).clone()
	} else {
		Bytes()
	}
	ex.decoded_pos += take
	ex.body_read += take

	if ex.decoded_pos >= dlen {
		ex.decoded.clear()
		ex.decoded_pos = 0
	}

	return out
}

fn feed_error(ex &ServeEx) Error {
	if ex.body_oversized { return Error("request body too large", kind: "EOVERFLOW") }
	return Error("malformed request body", kind: "EINVAL")
}

fn fill_h1_body(ex &ServeEx) Bool! {
	rc := ex.rt_conn
	if rc == null { return ok(false) }

	st := ms_serve_rt_conn_fill(rc, ex.deadline_ns).to_int()
	if st == MS_STATUS_OK { return ok(true) }
	if st != MS_STATUS_NONE { return error(status_to_error(st)) }

	mode := ex.dec.mode
	if (
		(mode == H1_BODY_LENGTH or mode == H1_BODY_CHUNKED)
		and not h1_body_is_done(ex.dec)
	) {
		return error(Error("unexpected EOF", kind: "EINVAL"))
	}

	return ok(false)
}

export fn read_h1_body(var ex &ServeEx, max UInt?) Bytes?! {
	send_100_continue(ex)?

	while true {
		if ex.decoded_pos < ex.decoded.length() { return ok(pop_decoded(ex, max)) }
		if h1_body_is_done(ex.dec) { return ok(null) }
		if not feed_h1_input(ex) { return error(feed_error(ex)) }
		if ex.decoded_pos < ex.decoded.length() { return ok(pop_decoded(ex, max)) }
		if h1_body_is_done(ex.dec) { return ok(null) }
		if not fill_h1_body(ex)? { return ok(null) }
	}
}

fn put_h1_head(
	var out &BytesBuilder, flags Int, hold staged &HttpHeaders, hold first &Bytes,
	length UInt?
) Void {
	if (flags & 1) != 0 {
		if length != null and not staged.contains("Content-Length") {
			h1_write_header_number(out, "Content-Length", length)
		}
		if not first.is_empty() and not staged.contains("Content-Type") {
			h1_write_header_str(out, "Content-Type", http_detect_content_type(first))
		}
	}

	if (flags & 2) == 0 { h1_write_header_str(out, "Connection", "close") }
	if (flags & 4) != 0 { h1_write_header_str(out, "Transfer-Encoding", "chunked") }
	write_h1_headers(out, staged)
	out.append_bytes("\r\n".view_bytes())
}

fn append_h1_first_body(var ex &ServeEx, hold first &Bytes, chunked Bool) Void {
	if not body_allowed(ex.status) or first.is_empty() or ex.is_head { return }

	if chunked {
		h1_write_chunk(ex.out_buf, first)
	} else {
		ex.out_buf.append_bytes(first)
	}

	ex.resp_written += first.length()
}

export fn flush_h1_first(var ex &ServeEx, hold first &Bytes, length UInt?) Void! {
	if ex.response_started { return ok() }

	ex.out_buf.clear()
	h1_write_status_line(ex.out_buf, ex.status)
	if not ex.staged_hdrs.contains("Date") {
		append_cached_date(ex.dcache_buf, ex.dcache_sec, ex.out_buf)
	}

	allowed := body_allowed(ex.status)
	chunked := allowed and length == null and not ex.is_head
	flags := (
		(if allowed { 1 } else { 0 }) + (if ex.keep_alive { 2 } else { 0 })
		+ (if chunked { 4 } else { 0 })
	)
	put_h1_head(ex.out_buf, flags, ex.staged_hdrs, first, length)
	append_h1_first_body(ex, first, chunked)
	ex.response_started = true
	ex.chunked_out = chunked

	write_err := write_out(ex.rt_conn, ex.out_buf, ex.deadline_ns)
	if write_err != MS_STATUS_OK { return error(status_to_error(write_err)) }
}

export fn try_write_h1_error(
	var ex &ServeEx, status Int, reason &String, close Bool
) Bool {
	rb := reason.view_bytes()
	ex.out_buf.clear()
	h1_write_status_line(ex.out_buf, status)
	append_cached_date(ex.dcache_buf, ex.dcache_sec, ex.out_buf)
	h1_write_header_number(ex.out_buf, "Content-Length", rb.length() + 1)
	h1_write_header_str(ex.out_buf, "Content-Type", "text/plain; charset=utf-8")
	h1_write_header_str(ex.out_buf, "X-Content-Type-Options", "nosniff")
	if close { h1_write_header_str(ex.out_buf, "Connection", "close") }
	ex.out_buf.append_bytes("\r\n".view_bytes())
	ex.out_buf.append_bytes(rb)
	ex.out_buf.append(b'\n')
	return write_out(ex.rt_conn, ex.out_buf, -1) == MS_STATUS_OK
}

export fn write_h1_body(var ex &ServeEx, hold data &Bytes) Void! {
	if not ex.response_started { return flush_h1_first(ex, data, null) }
	if data.is_empty() { return ok() }

	ex.out_buf.clear()

	if ex.chunked_out {
		h1_write_chunk(ex.out_buf, data)
	} else {
		ex.out_buf.append_bytes(data)
	}

	ex.resp_written += data.length()

	write_err := write_out(ex.rt_conn, ex.out_buf, ex.deadline_ns)
	if write_err != MS_STATUS_OK { return error(status_to_error(write_err)) }
}

fn close_hijacked(conn Ptr[ServeConn]) Void {
	hij := msstd_serve_rt_conn_take_hijacked(serve_addr_to_int(conn.address()))
	if not hij.is_ok() { return }

	hc := hij.get()

	if hc != null {
		h := NativeHandle(raw: hc)
		msstd_net_handle_close(h.raw)
	}
}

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

	if ms_serve_rt_conn_fill(conn, deadline).to_int() != MS_STATUS_OK { return null }

	return dropped
}

fn drain_h1_body(var ex &ServeEx, conn Ptr[ServeConn]) Bool {
	if ex.body_bad { return false }
	if ex.dec.mode == H1_BODY_NONE { return true }

	if h1_body_is_done(ex.dec) {
		if ex.decoded_pos != 0 { ex.decoded.clear() }
		return true
	}

	ex.decoded.clear()
	ex.decoded_pos = 0

	var drained UInt = 0
	var done = h1_body_is_done(ex.dec)
	var failed = false

	while not done and not failed and drained < DRAIN_LIMIT {
		n := drain_round(conn, ex.deadline_ns, ex.dec, ex.decoded)

		if n == null {
			failed = true
		} else {
			drained += n
		}

		done = h1_body_is_done(ex.dec)
	}

	return done and not failed
}

fn finish_started(var ex &ServeEx, conn Ptr[ServeConn]) Bool {
	if not drain_h1_body(ex, conn) {
		serve_drain_peer(conn)
		return false
	}

	if not ex.keep_alive or ms_serve_rt_conn_get(conn, CONN_IS_CLOSING) != 0 {
		ms_serve_rt_conn_end(conn, false)
		return false
	}

	return true
}

fn finish_failed(var ex &ServeEx, conn Ptr[ServeConn], timed Bool) Bool {
	if ex.response_started {
		ms_serve_rt_conn_end(conn, false)
		return false
	}

	plan := error_plan(ex, timed)
	drained := not plan.force_close and drain_h1_body(ex, conn)
	close_conn := (
		plan.force_close or not drained or not ex.keep_alive
		or ms_serve_rt_conn_get(conn, CONN_IS_CLOSING) != 0
	)
	if not try_write_h1_error(ex, plan.status, plan.reason, close_conn) {
		return false
	}
	if not close_conn and ms_serve_rt_conn_get(conn, CONN_IS_CLOSING) == 0 {
		return true
	}

	if drained { ms_serve_rt_conn_end(conn, false) } else { serve_drain_peer(conn) }

	return false
}

fn flush_empty_response(var ex &ServeEx) Bool {
	var length UInt? = 0

	if not ex.headers_sent {
		ex.status = 204
		ex.headers_sent = true
		ex.staged_hdrs = headers()
		length = null
	}

	return not flush_h1_first(ex, Bytes(), length).is_error()
}

fn write_last_chunk(ex &ServeEx, conn Ptr[ServeConn]) Bool {
	end_chunk := "0\r\n\r\n".view_bytes()
	return (
		ms_serve_rt_conn_write_ptr(
			conn, bytes_ptr(end_chunk), end_chunk.length(), ex.deadline_ns
		).to_int() == MS_STATUS_OK
	)
}

fn finish_completed(var ex &ServeEx, conn Ptr[ServeConn]) Bool {
	var ok_open = true

	if not ex.response_started {
		ok_open = flush_empty_response(ex)
	} else if ex.chunked_out {
		ok_open = write_last_chunk(ex, conn)
	}

	drained := drain_h1_body(ex, conn)
	closing := ms_serve_rt_conn_get(conn, CONN_IS_CLOSING) != 0
	if ok_open and drained and ex.keep_alive and not closing { return true }

	if ok_open and drained {
		ms_serve_rt_conn_end(conn, false)
	} else if ok_open {
		serve_drain_peer(conn)
	}

	return false
}

fn finish_h1_ordinary(var ex &ServeEx, conn Ptr[ServeConn], failure Int) Bool {
	late := ex.deadline_ns >= 0 and serve_deadline_after(0) > ex.deadline_ns
	if failure != 0 or late { return finish_failed(ex, conn, late or failure == 3) }
	if ex.response_started and not ex.chunked_out { return finish_started(ex, conn) }

	return finish_completed(ex, conn)
}

export fn finish_h1_request(var ex &ServeEx, failure Int) Bool {
	conn := ex.rt_conn
	if conn == null { return false }

	if ex.upgraded or ex.upgrade_rejected {
		if ex.upgraded { close_hijacked(conn) } else { ms_serve_rt_conn_end(conn, false) }

		return false
	}

	return finish_h1_ordinary(ex, conn, failure)
}
