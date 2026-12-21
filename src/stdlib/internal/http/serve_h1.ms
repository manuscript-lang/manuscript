// ms: allow_effect ffi

import (
	Bytes, BytesBuilder from "@std/bytes.ms",
	Ptr, bytes_ptr from "@std/c.ms",
	Error from "@std/core.ms",
	HttpHeaders, headers from "@std/net/http.ms",

	ms_net_handle_free, ms_serve_ptr_to_int, ms_serve_rt_call_handler,
	ms_serve_rt_conn_consume, ms_serve_rt_conn_end, ms_serve_rt_conn_fill,
	ms_serve_rt_conn_get, ms_serve_rt_conn_set, ms_serve_rt_conn_slot,
	ms_serve_rt_conn_write_ptr, msstd_net_handle_close,
	msstd_serve_rt_conn_take_hijacked,
	msstd_serve_rt_conn_unread from "@std/internal/abi/net.ms",
	MS_STATUS_NONE, MS_STATUS_OK,
	MS_STATUS_TIMED_OUT from "@std/internal/abi/status.ms",
	ServeConn from "@std/internal/abi/types.ms",
	H1BodyDecoder, H1Framing, H1_BODY_CHUNKED, H1_BODY_LENGTH, H1_BODY_NONE,
	bad_framing, framed, h1_body_feed, h1_body_is_done, h1_body_new,
	h1_request_framing_raw from "@std/internal/http/h1_body.ms",
	H1ParseRawResult, HeadParse, h1_parse_request_raw, h1_write_chunk,
	h1_write_header_line, h1_write_header_number, h1_write_header_str,
	h1_write_status_line from "@std/internal/http/h1_parse.ms",
	CONN_IS_CLOSING, CONN_MAX_BODY, CONN_MAX_HEADER, CONN_SET_IDLE, CONN_TIMEOUT_NS,
	CONN_UNREAD_LEN, DRAIN_LIMIT, ServeEx, admission_problem, append_cached_date,
	body_allowed, error_plan, new_serve_ex, serve_addr_to_int, serve_deadline_after,
	serve_drain_peer, status_to_error, wait_conn_input,
	write_out from "@std/internal/http/serve.ms",
	headers_from_head from "@std/internal/http/serve_ex.ms",
	http_detect_content_type, http_target_parse, http_target_scan_fast,
	http_valid_authority from "@std/internal/http/wire.ms",
	buf_alloc_slot, buf_free_slot, buf_slot_ref from "@std/internal/runtime/buf.ms",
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

fn try_write_h1_error(var ex &ServeEx, status Int, reason &String, close Bool) Bool {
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
	hc := msstd_serve_rt_conn_take_hijacked(conn)

	if hc != null {
		msstd_net_handle_close(hc)
		ms_net_handle_free(hc)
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

fn finish_h1_request(var ex &ServeEx, failure Int) Bool {
	conn := ex.rt_conn
	if conn == null { return false }

	if ex.upgraded or ex.upgrade_rejected {
		if ex.upgraded { close_hijacked(conn) } else { ms_serve_rt_conn_end(conn, false) }

		return false
	}

	return finish_h1_ordinary(ex, conn, failure)
}

enum H1Try {
	NeedMore
	Served(stay Bool)
	Refused
}

type H1Limits {
	max_hdr, max_body, timeout_ns Int
}

fn reject_h1_unread(var ex &ServeEx, consume_n UInt, status Int, reason &String) H1Try {
	rt_conn := ex.rt_conn
	if rt_conn != null and consume_n > 0 {
		ms_serve_rt_conn_consume(rt_conn, consume_n)
	}
	void try_write_h1_error(ex, status, reason, true)
	return H1Try.Refused
}

fn host_problem(hold unread &Bytes, pres &H1ParseRawResult) String {
	if pres.minor == 1 and pres.hosts == 0 { return "missing required Host header" }
	if pres.hosts > 1 { return "too many Host headers" }
	if (
		pres.hosts == 1
		and not http_valid_authority(unread, pres.host_off, pres.host_len)
	) {
		return "invalid Host header"
	}

	return ""
}

fn check_h1_head(hold unread &Bytes, pres &H1ParseRawResult) H1Framing {
	problem := host_problem(unread, pres)
	if not problem.is_empty() { return bad_framing(false, 400, problem.clone()) }
	if not pres.has_te and not pres.has_cl { return framed(H1_BODY_NONE, 0, false) }

	return h1_request_framing_raw(pres.minor, unread.view(0, pres.used))
}

type H1Target {
	status Int = 0
	reason, host String = ""
	use_raw Bool = false
	path_off, path_len, query_off, query_len UInt = 0
}

fn resolve_h1_target(
	hold unread &Bytes, pres &H1ParseRawResult, rt_conn Ptr[ServeConn], var ex &ServeEx
) H1Target {
	scan := http_target_scan_fast(unread, pres.target_off, pres.target_len)

	if scan.clean {
		ms_serve_rt_conn_consume(rt_conn, pres.used)
		return H1Target(
			use_raw: true, path_off: scan.path_off, path_len: scan.path_len,
			query_off: scan.query_off, query_len: scan.query_len
		)
	}

	var parsed = http_target_parse(unread, pres.target_off, pres.target_len)
	ms_serve_rt_conn_consume(rt_conn, pres.used)
	if parsed.is_error() {
		return H1Target(status: 400, reason: parsed.err().message.clone())
	}

	var tres = parsed.get()
	if tres.path == "*" and pres.method_code != 7 {
		return H1Target(status: 400, reason: "asterisk-form target needs OPTIONS")
	}

	ex.path = tres.path.clone()
	ex.query = tres.query.clone()

	authority := tres.host
	return H1Target(host: authority.clone() or "")
}

fn reset_exchange(var ex &ServeEx) Void {
	ex.ws_shared = 0
	ex.decoded_pos = 0
	ex.status = 0
	ex.is_h2 = false
	ex.continue_sent = false
	ex.headers_sent = false
	ex.response_started = false
	ex.response_closed = false
	ex.response_complete = false
	ex.chunked_out = false
	ex.upgraded = false
	ex.upgrade_rejected = false
	ex.body_bad = false
	ex.body_oversized = false
	ex.response_oversized = false
	ex.body_read = 0
	ex.resp_written = 0
}

fn start_exchange(
	var ex &ServeEx, hold head &BytesBuilder, pres &H1ParseRawResult,
	framing &H1Framing, target &H1Target
) Bool {
	reset_exchange(ex)
	ex.method_code = pres.method_code
	ex.minor = pres.minor
	ex.is_head = pres.method_code == 2
	ex.keep_alive = not pres.has_close and (pres.minor != 0 or pres.has_keep_alive)
	ex.expect_continue = pres.expect_continue
	ex.use_raw_target = target.use_raw
	ex.raw_path_off = target.path_off
	ex.raw_path_len = target.path_len
	ex.raw_query_off = target.query_off
	ex.raw_query_len = target.query_len

	req_bv := head.view(0, head.length())
	ex.req_blob_addr = ms_serve_ptr_to_int(bytes_ptr(req_bv))
	ex.req_blob_len = req_bv.length()

	dec := h1_body_new(framing.kind, framing.length)
	done := h1_body_is_done(dec)
	ex.dec = dec

	if not framing.has_te and target.host.is_empty() {
		ex.use_raw_req_hdrs = true
	} else {
		var staged = headers_from_head(req_bv)
		if framing.has_te { staged.remove("Transfer-Encoding") }

		if not target.host.is_empty() {
			staged.remove("Host")
			void staged.append("Host", target.host)
		}

		ex.req_hdrs = staged
		ex.use_raw_req_hdrs = false
	}

	return done
}

fn late_h1_problem(
	rt_conn Ptr[ServeConn], pres &H1ParseRawResult, head &H1Framing, lim &H1Limits
) H1Framing {
	if not pres.text { return bad_framing(false, 400, "invalid UTF-8 request") }

	body_limit := lim.max_body.to_uint64()
	if head.kind == H1_BODY_LENGTH and body_limit != null and head.length > body_limit {
		return bad_framing(false, 413, "invalid or oversized request body")
	}

	busy := admission_problem(rt_conn)
	if not busy.is_empty() { return bad_framing(false, 503, busy) }

	return framed(H1_BODY_NONE, 0, false)
}

fn run_h1_staged(
	slot Ptr[ServeEx], rt_conn Ptr[ServeConn], deadline Int, watch_peer Bool
) H1Try {
	watch_flag UInt8 := if watch_peer { 1 } else { 0 }
	failure := ms_serve_rt_call_handler(
		rt_conn, serve_addr_to_int(slot.address()), deadline, watch_flag
	).to_int()
	void ms_serve_rt_conn_slot(rt_conn, false)

	var done = buf_slot_ref[ServeEx](slot)
	return H1Try.Served(finish_h1_request(done, failure))
}

fn try_h1_unread(
	slot Ptr[ServeEx], rt_conn Ptr[ServeConn], lim &H1Limits, var head &BytesBuilder
) H1Try {
	unread := msstd_serve_rt_conn_unread(rt_conn)
	pres := h1_parse_request_raw(unread, lim.max_hdr.to_uint64() or 0, head)
	if pres.state == HeadParse.Partial { return H1Try.NeedMore }

	ms_serve_rt_conn_set(rt_conn, CONN_SET_IDLE, 0)

	var ex = buf_slot_ref[ServeEx](slot)
	if pres.state == HeadParse.Bad {
		return reject_h1_unread(ex, 0, pres.bad_status, pres.bad_reason)
	}

	req_deadline := serve_deadline_after(lim.timeout_ns)
	framing := check_h1_head(unread, pres)
	if framing.status != 0 {
		return reject_h1_unread(ex, pres.used, framing.status, framing.reason)
	}

	if pres.method_code == 0 {
		ex.method = unread.view(0, pres.method_len).decode_utf8() or ""
	}

	target := resolve_h1_target(unread, pres, rt_conn, ex)
	if target.status != 0 {
		return reject_h1_unread(ex, 0, target.status, target.reason)
	}

	late := late_h1_problem(rt_conn, pres, framing, lim)
	if late.status != 0 {
		return reject_h1_unread(ex, 0, late.status, late.reason)
	}

	body_done := start_exchange(ex, head, pres, framing, target)
	ex.deadline_ns = req_deadline
	return run_h1_staged(
		slot, rt_conn, req_deadline, body_done and not pres.has_upgrade
	)
}

fn wait_for_input(slot Ptr[ServeEx], rt_conn Ptr[ServeConn], ulen, deadline Int) Bool {
	var taken = false
	fst := wait_conn_input(rt_conn, ulen == 0, deadline, taken)
	if fst == MS_STATUS_OK { return true }

	if fst == MS_STATUS_TIMED_OUT and ulen > 0 {
		var ex = buf_slot_ref[ServeEx](slot)
		void try_write_h1_error(ex, 408, "request timeout", false)
	}

	return false
}

fn serve_next_h1_request(
	slot Ptr[ServeEx], rt_conn Ptr[ServeConn], lim &H1Limits, var head &BytesBuilder
) Bool {
	var req_deadline = -1

	while true {
		ulen := ms_serve_rt_conn_get(rt_conn, CONN_UNREAD_LEN)

		if ulen > 0 {
			match try_h1_unread(slot, rt_conn, lim, head) {
				Served(stay) => return stay
				Refused => return false
				NeedMore => ms_serve_rt_conn_set(rt_conn, CONN_SET_IDLE, 0)
			}
		}

		if req_deadline < 0 or ulen == 0 {
			req_deadline = serve_deadline_after(lim.timeout_ns)
		}
		if not wait_for_input(slot, rt_conn, ulen, req_deadline) { return false }
	}
}

export fn serve_h1_conn(rt_conn Ptr[ServeConn]) Void {
	lim := H1Limits(
		max_hdr: ms_serve_rt_conn_get(rt_conn, CONN_MAX_HEADER),
		max_body: ms_serve_rt_conn_get(rt_conn, CONN_MAX_BODY),
		timeout_ns: ms_serve_rt_conn_get(rt_conn, CONN_TIMEOUT_NS)
	)
	slot := buf_alloc_slot(new_serve_ex(rt_conn, null, lim.max_body, lim.max_hdr, -1))
	var head = BytesBuilder()
	while ms_serve_rt_conn_get(rt_conn, CONN_IS_CLOSING) == 0 {
		if not serve_next_h1_request(slot, rt_conn, lim, head) { break }
	}
	buf_free_slot[ServeEx](slot)
}
