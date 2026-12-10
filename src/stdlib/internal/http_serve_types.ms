// ms: allow_effect ffi

import (
	BytesBuilder from "@std/bytes.ms",
	CSize, Ptr, bytes_ptr, c_size from "@std/c.ms",

	count_of, to_csize from "@std/internal/c_int.ms",
	clamp_int, monotonic_ns from "@std/internal/clock.ms",
	timed_out from "@std/internal/errors.ms",
	ms_serve_int_to_ptr,
	ms_serve_realtime_seconds,
	ms_serve_rt_conn_admit,
	ms_serve_rt_conn_consume,
	ms_serve_rt_conn_fill,
	ms_serve_rt_conn_get,
	ms_serve_rt_conn_shutdown_write,
	ms_serve_rt_conn_write_ptr,
	ms_serve_slots_free,
	ms_serve_slots_new,
	ms_token_free,
	ms_token_post,
	msrt_serve_slot_swap from "@std/internal/http.ms",
	H1BodyDecoder from "@std/internal/http_h1_body.ms",
	h1_format_date from "@std/internal/http_h1_resp.ms",
	H2ChunkNode, H2NvNode, NgH2State from "@std/internal/http_h2_ffi.ms",
	HeaderStore from "@std/internal/http_headers.ms",
)

export DRAIN_LIMIT UInt := 262144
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
export SLOT_REQ_GROUPS := 7
export SLOT_REQ_VALS := 8
export SLOT_STAGED_GROUPS := 9
export SLOT_STAGED_VALS := 10
export SLOT_DCACHE_BUF := 5
export SLOT_METHOD := 13
export SLOT_PATH := 14
export SLOT_QUERY := 15

export extern fn calloc(count, size CSize) Ptr[Void]?

export extern fn free(ptr Ptr[Void]?) Void

export extern type H2Stream {
	conn Ptr[H2Conn]?
	rt_conn Ptr[Void]?
	stream_id Int64
	token, task UInt64
	inbox_head, inbox_tail Ptr[H2ChunkNode]?
	inbox_pos UInt64
	end_in, reset, end_stream_init, deadline_ns Int64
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
	method_code, minor, dec_mode Int64
	decoded_pos UInt64
	dcache_sec, deadline_ns, max_response Int64
	resp_written UInt64
	status Int64
	is_h2, is_head, keep_alive, expect_continue, headers_sent, response_started, response_complete, response_closed UInt8
	chunked_out, upgraded, upgrade_rejected, body_bad, body_oversized, response_oversized, use_raw_req_hdrs, use_raw_target UInt8
	req_blob_addr Int64
	raw_path_off, raw_path_len, raw_query_off, raw_query_len UInt64
	req_blob_len UInt64
	req_groups_addr Int64
	req_groups_len UInt64
	req_vals_addr Int64
	req_vals_len UInt64
	h2_stream Ptr[H2Stream]?
	ws_shared, dec_state Int64
	dec_remaining, dec_size_len, dec_trailer_len UInt64
	has_tls, continue_sent, max_body, max_header Int64
	body_read UInt64
}

export fn serve_addr_to_int(a UInt64) Int {
	if a >= 9223372036854775808 {
		return ((a - 9223372036854775808).to_int() or 0) + (-9223372036854775807 - 1)
	}
	return a.to_int() or 0
}

export fn serve_deadline_after(t Int) Int {
	if t < 0 { return -1 }

	now := clamp_int(monotonic_ns())
	if t >= 9223372036854775807 - now { return 9223372036854775807 }

	return now + t
}

export fn serve_drain_peer(c Ptr[Void]) Void {
	if ms_serve_rt_conn_get(c, CONN_CANCELLED) != 0 { return }

	ms_serve_rt_conn_shutdown_write(c)

	pre := count_of(ms_serve_rt_conn_get(c, CONN_UNREAD_LEN))
	if pre > 0 { ms_serve_rt_conn_consume(c, pre) }

	dl := serve_deadline_after(50000000)
	var d UInt = 0

	while d < 4096 and ms_serve_rt_conn_get(c, CONN_EOF) == 0 {
		if ms_serve_rt_conn_fill(c, dl).to_int() != 0 { break }

		n := count_of(ms_serve_rt_conn_get(c, CONN_UNREAD_LEN))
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

// A copy of the string, bytes or int list held in cell `idx` of `slots`; the cell keeps
// its value.
export fn slot_clone_str(slots Ptr[Void], idx Int) String {
	var held = ""
	msrt_serve_slot_swap(slots, idx, held)

	copy := held.clone()
	msrt_serve_slot_swap(slots, idx, held)
	return copy
}

export fn slot_clone_bb(slots Ptr[Void], idx Int) BytesBuilder {
	var held = BytesBuilder()
	msrt_serve_slot_swap(slots, idx, held)

	var copy = BytesBuilder()
	copy.append_bytes(held.view(0, held.length()))
	msrt_serve_slot_swap(slots, idx, held)
	return copy
}

export fn slot_clone_ints(slots Ptr[Void], idx Int) List[UInt] {
	var held List[UInt] = []
	msrt_serve_slot_swap(slots, idx, held)

	copy := held.clone()
	msrt_serve_slot_swap(slots, idx, held)
	return copy
}

export fn swap_hdrs(slots Ptr[Void], bidx, gidx, vidx Int, var h HeaderStore) Void {
	msrt_serve_slot_swap(slots, bidx, h.blob)
	msrt_serve_slot_swap(slots, gidx, h.groups)
	msrt_serve_slot_swap(slots, vidx, h.vals)
}

export fn swap_dec(var box ServeEx, slots Ptr[Void], var dec H1BodyDecoder) Void {
	box.dec_mode = dec.mode
	box.dec_state = dec.state
	box.dec_remaining = dec.remaining
	box.dec_size_len = dec.size_len
	box.dec_trailer_len = dec.trailer_len
	msrt_serve_slot_swap(slots, SLOT_DEC_LINE, dec.line)
}

export fn load_dec(box &ServeEx, slots Ptr[Void]) H1BodyDecoder {
	var dec = H1BodyDecoder(
		mode: box.dec_mode, state: box.dec_state, remaining: box.dec_remaining,
		size_len: box.dec_size_len, trailer_len: box.dec_trailer_len,
		line: BytesBuilder()
	)
	msrt_serve_slot_swap(slots, SLOT_DEC_LINE, dec.line)
	return dec
}

export fn refresh_dcache(
	slots Ptr[Void], var dcache_sec Int64, var dcache BytesBuilder
) Void {
	now := ms_serve_realtime_seconds()
	msrt_serve_slot_swap(slots, SLOT_DCACHE_BUF, dcache)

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
	msrt_serve_slot_swap(slots, SLOT_DCACHE_BUF, db)
}

export fn date_value_str(slots Ptr[Void], var dcache_sec Int64) String {
	var db = BytesBuilder()
	refresh_dcache(slots, dcache_sec, db)

	res := if db.length() == 70 {
		db.view(23, 52).decode_utf8() or ""
	} else {
		""
	}
	msrt_serve_slot_swap(slots, SLOT_DCACHE_BUF, db)
	return res
}

// The HTTP/2 `date` header value of the current second, formatted once.
export type H2DateCache {
	sec Int64
	cached String
}

export fn h2_date_value_str(var cache H2DateCache) String {
	now := ms_serve_realtime_seconds()

	if cache.sec != now or cache.cached.is_empty() {
		cache.cached = h1_format_date(now).view(6, 35).decode_utf8() or ""
		cache.sec = now
	}

	return cache.cached.clone()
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

export fn swap_staged(slots Ptr[Void], var h HeaderStore) Void {
	swap_hdrs(slots, SLOT_STAGED_BLOB, SLOT_STAGED_GROUPS, SLOT_STAGED_VALS, h)
}

export fn swap_request_hdrs(slots Ptr[Void], var h HeaderStore) Void {
	swap_hdrs(slots, SLOT_REQ_BLOB, SLOT_REQ_GROUPS, SLOT_REQ_VALS, h)
}

// Writes the bytes in `out` to the connection and returns the I/O status.
export fn write_out(rc Ptr[Void]?, hold out &BytesBuilder, deadline Int) Int {
	if rc == null { return MS_STATUS_OK }
	return ms_serve_rt_conn_write_ptr(
		rc, bytes_ptr(out.view(0, out.length())), out.length(), deadline
	).to_int()
}

// Allocates the exchange of one request, or returns null when memory runs out. A
// stream of an HTTP/2 connection passes `sp`.
export fn new_serve_ex(
	rt_conn Ptr[Void], sp Ptr[H2Stream]?, max_body, max_header, deadline Int
) Ptr[ServeEx]? {
	raw := calloc(to_csize(1), to_csize(c_size[ServeEx]()))
	if raw == null { return null }

	slots_opt := ms_serve_slots_new()

	if slots_opt == null {
		free(raw)
		return null
	}

	ex_ptr Ptr[ServeEx] := raw
	slots Ptr[Void] := slots_opt
	is_h2 := sp != null
	ex_ptr.write(ServeEx(
		rt_conn: rt_conn, h2_stream: sp, slots: slots, ws_shared: 0, method_code: 0,
		dec_mode: 0, dec_state: 0, dec_remaining: 0, dec_size_len: 0,
		dec_trailer_len: 0, decoded_pos: 0, dcache_sec: -1,
		minor: if is_h2 { 0 } else { 1 }, status: 0, is_h2: if is_h2 { 1 } else { 0 },
		is_head: 0, has_tls: ms_serve_rt_conn_get(rt_conn, CONN_HAS_TLS), keep_alive: 0,
		expect_continue: 0, continue_sent: 0, headers_sent: 0, response_started: 0,
		response_closed: 0, response_complete: 0, chunked_out: 0, upgraded: 0,
		upgrade_rejected: 0, body_bad: 0, body_oversized: 0, response_oversized: 0,
		deadline_ns: deadline, max_body: max_body,
		max_response: ms_serve_rt_conn_get(rt_conn, CONN_MAX_RESPONSE),
		max_header: max_header, body_read: 0, resp_written: 0, req_blob_addr: 0,
		req_blob_len: 0, req_groups_addr: 0, req_groups_len: 0, req_vals_addr: 0,
		req_vals_len: 0, use_raw_req_hdrs: 0, use_raw_target: 0, raw_path_off: 0,
		raw_path_len: 0, raw_query_off: 0, raw_query_len: 0
	))
	return ex_ptr
}

export fn free_serve_ex(ex_ptr Ptr[ServeEx]) Void {
	slots := ex_ptr.read().slots
	if slots != null { ms_serve_slots_free(slots) }
	free(ex_ptr)
}

// The error response for a request whose handler failed or timed out.
export type ErrorPlan {
	status Int
	reason String
	force_close Bool
}

export fn error_plan(box &ServeEx, timed Bool) ErrorPlan {
	if timed {
		return ErrorPlan(status: 504, reason: "request failed", force_close: false)
	}
	if box.body_bad != 0 {
		return ErrorPlan(
			status: 400, reason: "malformed request body", force_close: true
		)
	}
	if box.body_oversized != 0 {
		return ErrorPlan(
			status: 413, reason: "invalid or oversized request body", force_close: false
		)
	}

	return ErrorPlan(status: 500, reason: "request failed", force_close: false)
}

// Why the connection cannot take another request, or empty after admitting it.
export fn admission_problem(rt_conn Ptr[Void]) String {
	if ms_serve_rt_conn_get(rt_conn, CONN_IS_CLOSING) != 0 { return "server closed" }
	if ms_serve_rt_conn_admit(rt_conn) == 0 { return "server busy" }

	return ""
}
