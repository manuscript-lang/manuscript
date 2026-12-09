// ms: allow_effect ffi

import (
	BytesBuilder from "@std/bytes.ms",
	CSize, Ptr from "@std/c.ms",
	Error from "@std/core.ms",

	timed_out from "@std/internal/errors.ms",
	ms_sched_now,
	ms_serve_int_to_ptr,
	ms_serve_realtime_seconds,
	ms_serve_rt_conn_consume,
	ms_serve_rt_conn_fill,
	ms_serve_rt_conn_get,
	ms_serve_rt_conn_shutdown_write,
	ms_token_free,
	ms_token_post,
	msstd_serve_slot_swap_bb,
	msstd_serve_slot_swap_ints from "@std/internal/http.ms",
	H1BodyDecoder from "@std/internal/http_h1_body.ms",
	h1_format_date from "@std/internal/http_h1_resp.ms",
	H2ChunkNode, H2NvNode, NgH2State from "@std/internal/http_h2.ms",
	HeaderStore from "@std/internal/http_headers.ms",
)

export DRAIN_LIMIT := 262144
export MS_STATUS_OK := 0
export MS_STATUS_CLOSED := 10
export MS_STATUS_TIMED_OUT := 13
export MS_STATUS_CANCELLED := 25
export CONN_MAX_BODY := 1
export CONN_MAX_RESPONSE := 2
export CONN_MAX_HEADER := 3
export CONN_TIMEOUT_NS := 4
export CONN_HAS_TLS := 6
export CONN_IS_H2 := 7
export CONN_IS_RESUMED := 8
export CONN_IS_CLOSING := 9
export CONN_EOF := 10
export CONN_CANCELLED := 11
export CONN_H2_HANDED := 13
export CONN_UNREAD_LEN := 14
export CONN_SET_IDLE := 0
export CONN_SET_H2_WRITER_PARKED := 1
export CONN_SET_H2_ACTIVE_STREAMS := 2
export I64_MAX := 9223372036854775807
export SLOT_REQ_BLOB := 0
export SLOT_STAGED_BLOB := 1
export SLOT_OUT_BUF := 2
export SLOT_DECODED := 3
export SLOT_DEC_LINE := 4
export SLOT_LEFTOVER := 6
export SLOT_REQ_GROUPS := 0
export SLOT_REQ_VALS := 1
export SLOT_STAGED_GROUPS := 2
export SLOT_STAGED_VALS := 3
export SLOT_DCACHE_BUF := 5
export SLOT_METHOD := 0
export SLOT_PATH := 1
export SLOT_QUERY := 2

export extern fn calloc(count, size CSize) Ptr[Void]?

export extern fn free(ptr Ptr[Void]?) Void

export extern type H2Stream {
	conn Ptr[H2Conn]?
	rt_conn Ptr[Void]?
	stream_id Int64
	token, task UInt64
	inbox_head, inbox_tail Ptr[H2ChunkNode]?
	inbox_pos, end_in, reset, end_stream_init, deadline_ns Int64
	fields Ptr[H2NvNode]?
	next Ptr[H2Stream]?
}

export extern type H2Conn {
	rt_conn Ptr[Void]?
	ng Ptr[NgH2State]?
	out_token, settle_token, writer_task UInt64
	pump_dead, writer_done, goaway_sent, last_stream_id, stream_count, write_timeout_ns, max_body, max_header, handler_timeout_ns Int64
	streams Ptr[H2Stream]?
}

export extern type ServeEx {
	slots Ptr[Void]?
	rt_conn Ptr[Void]?
	method_code, minor, dec_mode, decoded_pos Int64
	dcache_sec, deadline_ns, max_response, resp_written, status Int64
	is_h2, is_head, keep_alive, expect_continue, headers_sent, response_started, response_complete, response_closed UInt8
	chunked_out, upgraded, upgrade_rejected, body_bad, body_oversized, response_oversized, use_raw_req_hdrs, use_raw_target UInt8
	req_blob_addr, raw_path_off, raw_path_len, raw_query_off, raw_query_len Int64
	req_blob_len, req_groups_addr, req_groups_len, req_vals_addr, req_vals_len Int64
	h2_stream Ptr[H2Stream]?
	ws_shared, dec_state, dec_remaining, dec_size_len, dec_trailer_len, has_tls, continue_sent, max_body, max_header, body_read Int64
}

export fn serve_addr_to_int(a UInt64) Int {
	if a >= 9223372036854775808 {
		return ((a - 9223372036854775808).to_int() or 0) + (-9223372036854775807 - 1)
	}
	return a.to_int() or 0
}

export fn serve_deadline_after(t Int) Int {
	if t < 0 { return -1 }

	now := ms_sched_now()
	if t >= 9223372036854775807 - now { return 9223372036854775807 }

	return now + t
}

export fn serve_drain_peer(c Ptr[Void]) Void {
	if ms_serve_rt_conn_get(c, CONN_CANCELLED) != 0 { return }

	ms_serve_rt_conn_shutdown_write(c)

	pre := ms_serve_rt_conn_get(c, CONN_UNREAD_LEN)
	if pre > 0 { ms_serve_rt_conn_consume(c, pre) }

	dl := serve_deadline_after(50000000)
	var d = 0

	while d < 4096 and ms_serve_rt_conn_get(c, CONN_EOF) == 0 {
		if ms_serve_rt_conn_fill(c, dl).to_int() != 0 { break }

		n := ms_serve_rt_conn_get(c, CONN_UNREAD_LEN)
		d += n
		if n > 0 { ms_serve_rt_conn_consume(c, n) }
	}
}

export fn serve_token_post(token UInt64) Void {
	if token != 0 { ms_token_post(token, 0) }
}

export fn serve_token_free(token UInt64) Void {
	if token != 0 { void ms_token_free(token) }
}

export fn box_from_addr(addr Int) Ptr[ServeEx] {
	return ms_serve_int_to_ptr(addr)
}

export fn swap_hdrs(slots Ptr[Void], bidx, gidx, vidx Int, var h HeaderStore) Void {
	msstd_serve_slot_swap_bb(slots, bidx, h.blob)
	msstd_serve_slot_swap_ints(slots, gidx, h.groups)
	msstd_serve_slot_swap_ints(slots, vidx, h.vals)
}

export fn swap_dec(var box ServeEx, slots Ptr[Void], var dec H1BodyDecoder) Void {
	box.dec_mode = dec.mode
	box.dec_state = dec.state
	box.dec_remaining = dec.remaining
	box.dec_size_len = dec.size_len
	box.dec_trailer_len = dec.trailer_len
	msstd_serve_slot_swap_bb(slots, SLOT_DEC_LINE, dec.line)
}

export fn load_dec(box ServeEx, slots Ptr[Void]) H1BodyDecoder {
	var dec = H1BodyDecoder(
		mode: box.dec_mode, state: box.dec_state, remaining: box.dec_remaining,
		size_len: box.dec_size_len, trailer_len: box.dec_trailer_len,
		line: BytesBuilder()
	)
	msstd_serve_slot_swap_bb(slots, SLOT_DEC_LINE, dec.line)
	return dec
}

export fn refresh_dcache(
	slots Ptr[Void], var dcache_sec Int64, var dcache BytesBuilder
) Void {
	now := ms_serve_realtime_seconds()
	msstd_serve_slot_swap_bb(slots, SLOT_DCACHE_BUF, dcache)

	if dcache_sec != now or dcache.length() != 70 {
		dcache.clear()
		dcache.append_bytes("HTTP/1.1 200 OK\r\n".view_bytes())
		dcache.append_bytes(h1_format_date(now))
		dcache.append_bytes("Content-Length: ".view_bytes())
		dcache_sec = now
	}
}

export fn append_cached_date(
	slots Ptr[Void], var dcache_sec Int64, var out BytesBuilder
) Void {
	var db = BytesBuilder()
	refresh_dcache(slots, dcache_sec, db)
	if db.length() == 70 { out.append_bytes(db.view(17, 54)) }
	msstd_serve_slot_swap_bb(slots, SLOT_DCACHE_BUF, db)
}

export fn date_value_str(slots Ptr[Void], var dcache_sec Int64) String {
	var db = BytesBuilder()
	refresh_dcache(slots, dcache_sec, db)

	res := if db.length() == 70 {
		db.view(23, 52).decode_utf8() or ""
	} else {
		""
	}
	msstd_serve_slot_swap_bb(slots, SLOT_DCACHE_BUF, db)
	return res
}

export fn h2_date_value_str(var sec Int64, var cached String) String {
	now := ms_serve_realtime_seconds()

	if sec != now or cached.is_empty() {
		cached = h1_format_date(now).view(6, 35).decode_utf8() or ""
		sec = now
	}

	return cached.clone()
}

export fn status_to_error(st Int) Error {
	if st == MS_STATUS_TIMED_OUT {
		return timed_out()
	}
	if st == MS_STATUS_CANCELLED { return Error("cancelled", kind: "ECANCELED") }
	if st == MS_STATUS_CLOSED { return Error("closed", kind: "EBADF") }

	return Error("I/O failed", kind: "EIO")
}

export fn body_allowed(status Int) Bool {
	return status >= 200 and status != 204 and status != 304
}

export fn method_name_from_code(code Int) String {
	if code == 1 { return "GET" }
	if code == 2 { return "HEAD" }
	if code == 3 { return "POST" }
	if code == 4 { return "PUT" }
	if code == 5 { return "PATCH" }
	if code == 6 { return "DELETE" }
	if code == 7 { return "OPTIONS" }
	if code == 8 { return "CONNECT" }
	if code == 9 { return "TRACE" }

	return ""
}
