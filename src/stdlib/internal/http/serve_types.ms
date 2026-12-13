// ms: allow_effect ffi

import (
	Bytes, BytesBuilder from "@std/bytes.ms",
	Ptr, bytes_ptr, c_size from "@std/c.ms",
	HttpHeaders, headers from "@std/net/http.ms",

	ms_curl_transfer_free, ms_curl_transfer_head, ms_curl_transfer_read,
	ms_http_client_free, ms_serve_int_to_ptr, ms_serve_realtime_seconds,
	ms_serve_rt_address_text, ms_serve_rt_conn_consume, ms_serve_rt_conn_end,
	ms_serve_rt_conn_fill, ms_serve_rt_conn_get, ms_serve_rt_conn_idle,
	ms_serve_rt_conn_slot, ms_serve_rt_conn_write_ptr, ms_serve_rt_serving_free,
	ms_serve_rt_spec_free, ms_serve_rt_spec_retain, ms_serve_rt_worker_free,
	ms_token_free, ms_token_post, msstd_curl_client_get, msstd_curl_transfer_end,
	msstd_net_pending_release from "@std/internal/abi/net.ms",
	MS_STATUS_CANCELLED, MS_STATUS_CLOSED, MS_STATUS_OK,
	MS_STATUS_TIMED_OUT from "@std/internal/abi/status.ms",
	H2Session from "@std/internal/abi/types.ms",
	count_of from "@std/internal/c/int.ms",
	ms_alloc_zeroed, ms_free, msrt_bytes_adopt,
	text_from_c from "@std/internal/c/memory.ms",
	H1BodyDecoder from "@std/internal/http/h1_body.ms",
	h1_format_date from "@std/internal/http/h1_parse.ms",
	buf_elem_size, buf_put_slot, buf_slot_at, buf_take_slot,
	buf_view_at from "@std/internal/runtime/buf.ms",
	resource_closed, timed_out from "@std/internal/runtime/errors.ms",
	clamp_int, monotonic_ns from "@std/internal/time/clock.ms",
)

export extern type NativeHttpClientRaw

export type NativeHttpClient {
	raw Ptr[NativeHttpClientRaw]?
}

fn move NativeHttpClient.drop() Void {
	ms_http_client_free(self.raw)
}

export extern type NativeCurlTransferRaw

export type NativeCurlTransfer {
	raw Ptr[NativeCurlTransferRaw]?
}

fn move NativeCurlTransfer.drop() Void {
	ms_curl_transfer_free(self.raw)
}

export extern type NativeServingRaw

export type NativeServing {
	raw Ptr[NativeServingRaw]?
}

fn move NativeServing.drop() Void {
	ms_serve_rt_serving_free(self.raw)
}

export extern type NativeWorkerSpecRaw

export type NativeWorkerSpec {
	raw Ptr[NativeWorkerSpecRaw]?
}

fn move NativeWorkerSpec.drop() Void {
	ms_serve_rt_spec_free(self.raw)
}

fn NativeWorkerSpec.clone() NativeWorkerSpec {
	return NativeWorkerSpec(raw: ms_serve_rt_spec_retain(self.raw))
}

export extern type NativeWorkerRaw

export type NativeWorker {
	raw Ptr[NativeWorkerRaw]?
}

fn move NativeWorker.drop() Void {
	ms_serve_rt_worker_free(self.raw)
}

export type NativeAccepted {
	raw Int
}

fn move NativeAccepted.drop() Void {
	if self.raw != 0 { msstd_net_pending_release(self.raw) }
}

export CLIENT_CLOSED Int := 0
export CLIENT_DECOMPRESS Int := 1
export CLIENT_MAX_REDIRECTS Int := 2

export fn client_is_closed(c &NativeHttpClient) Bool {
	return msstd_curl_client_get(c.raw, CLIENT_CLOSED) != 0
}

export fn client_decompress(c &NativeHttpClient) Bool {
	return msstd_curl_client_get(c.raw, CLIENT_DECOMPRESS) != 0
}

export fn client_max_redirects(c &NativeHttpClient) Int {
	return msstd_curl_client_get(c.raw, CLIENT_MAX_REDIRECTS)
}

// The raw response head, copied out of the transfer.
// ms: allow_effect ffi
export fn curl_transfer_head(t &NativeCurlTransfer) Bytes {
	raw := ms_curl_transfer_head(t.raw)
	return msrt_bytes_adopt(raw.ptr, raw.len, raw.cap)
}

// The next body chunk (up to `max` bytes), or null once the body ends.
// ms: allow_effect ffi
export fn curl_transfer_read(t &NativeCurlTransfer, max UInt) Bytes?! {
	raw := ms_curl_transfer_read(t.raw, max)?
	if raw == null { return ok(null) }

	return ok(msrt_bytes_adopt(raw.ptr, raw.len, raw.cap))
}

export fn curl_transfer_discard(t &NativeCurlTransfer) Void {
	msstd_curl_transfer_end(t.raw, true)
}

export fn curl_transfer_close(t &NativeCurlTransfer) Void {
	msstd_curl_transfer_end(t.raw, false)
}

// ms: allow_effect ffi
export fn serve_rt_address(serving &NativeServing) String {
	return text_from_c(
		(
			buf
		) => ms_serve_rt_address_text(serving.raw, buf.pointer(), buf.length())
	)
}

// A serving connection owned by the C server runtime, and an opaque handle to a
// heap-allocated `ServeSlotData` record owned by `ServeEx`.
export extern type ServeConn

export extern type ServeSlots

type ServeSlotData {
	out_buf, decoded, dec_line, dcache_buf, leftover BytesBuilder
	method, path, query String
	req_hdrs, staged_hdrs HttpHeaders
}

fn slot_data_ptr(slots Ptr[ServeSlots]) Ptr[ServeSlotData]? {
	p Ptr[ServeSlotData]? := ms_serve_int_to_ptr(serve_addr_to_int(slots.address()))
	return p
}

// ms: allow_effect ffi
fn conn_admit(conn Ptr[ServeConn]) UInt8 {
	return ms_serve_rt_conn_slot(conn, 1)
}

// ms: allow_effect ffi
export fn conn_unadmit(conn Ptr[ServeConn]) Void {
	void ms_serve_rt_conn_slot(conn, 0)
}

// ms: allow_effect ffi
export fn conn_idle_list(conn Ptr[ServeConn]) Void {
	void ms_serve_rt_conn_idle(conn, 1)
}

// ms: allow_effect ffi
export fn conn_idle_unlist(conn Ptr[ServeConn]) UInt8 {
	return ms_serve_rt_conn_idle(conn, 0)
}

// ms: allow_effect ffi
export fn conn_shutdown_write(conn Ptr[ServeConn]) Void {
	ms_serve_rt_conn_end(conn, false)
}

// ms: allow_effect ffi
export fn conn_close(conn Ptr[ServeConn]) Void {
	ms_serve_rt_conn_end(conn, true)
}

export DRAIN_LIMIT UInt := 262144
export CONN_MAX_BODY := 1
CONN_MAX_RESPONSE := 2
export CONN_MAX_HEADER := 3
export CONN_TIMEOUT_NS := 4
export CONN_HAS_TLS := 6
export CONN_IS_H2 := 7
export CONN_IS_RESUMED := 8
export CONN_IS_CLOSING := 9
CONN_EOF := 10
CONN_CANCELLED := 11
export CONN_H2_HANDED := 13
export CONN_UNREAD_LEN := 14
export CONN_SET_IDLE := 0
export CONN_SET_H2_WRITER_PARKED := 1
export CONN_SET_H2_ACTIVE_STREAMS := 2
export SLOT_OUT_BUF := 0
export SLOT_DECODED := 1
export SLOT_DEC_LINE := 2
export SLOT_DCACHE_BUF := 3
export SLOT_LEFTOVER := 4
export SLOT_METHOD := 5
export SLOT_PATH := 6
export SLOT_QUERY := 7
export SLOT_REQ_HDRS := 8
SLOT_STAGED_HDRS := 9

export extern type H2Stream {
	conn Ptr[H2Conn]?
	rt_conn Ptr[ServeConn]?
	stream_id Int64
	token, task UInt64
	end_in, reset, end_stream_init, deadline_ns Int64
	next Ptr[H2Stream]?
}

export extern type H2Conn {
	rt_conn Ptr[ServeConn]?
	ng Ptr[H2Session]?
	out_token, settle_token, writer_task UInt64
	pump_dead, writer_done, goaway_sent, last_stream_id, stream_count, write_timeout_ns, max_body, max_header, handler_timeout_ns Int64
	streams Ptr[H2Stream]?
}

export extern type ServeEx {
	slots Ptr[ServeSlots]?
	rt_conn Ptr[ServeConn]?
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
	h2_stream Ptr[H2Stream]?
	ws_shared, dec_state Int64
	dec_remaining, dec_size_len, dec_trailer_len UInt64
	has_tls, continue_sent, max_body, max_header Int64
	body_read UInt64
}

export fn serve_addr_to_int(a UInt64) Int {
	return a.to_int_wrapping()
}

export fn serve_deadline_after(t Int) Int {
	if t < 0 { return -1 }

	now := clamp_int(monotonic_ns())
	if t >= 9223372036854775807 - now { return 9223372036854775807 }

	return now + t
}

export fn serve_drain_peer(c Ptr[ServeConn]) Void {
	if ms_serve_rt_conn_get(c, CONN_CANCELLED) != 0 { return }

	conn_shutdown_write(c)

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

// A copy of the string or headers held in `slots`; the slot keeps its value.
export fn slot_clone_str(slots Ptr[ServeSlots], idx Int) String {
	s := buf_view_at[ServeSlotData](slot_data_ptr(slots), 1, 0)
	if idx == SLOT_METHOD { return s.method.clone() }
	if idx == SLOT_PATH { return s.path.clone() }

	return s.query.clone()
}

export fn slot_clone_headers(slots Ptr[ServeSlots], idx Int) HttpHeaders {
	s := buf_view_at[ServeSlotData](slot_data_ptr(slots), 1, 0)
	if idx == SLOT_REQ_HDRS { return s.req_hdrs.clone() }

	return s.staged_hdrs.clone()
}

export fn take_bytes_slot(slots Ptr[ServeSlots], idx Int) BytesBuilder {
	cell := buf_slot_at[ServeSlotData](slot_data_ptr(slots), 1, 0)
	var held = buf_take_slot[ServeSlotData](cell)
	var out = BytesBuilder()

	if idx == SLOT_OUT_BUF {
		out = held.out_buf
		held.out_buf = BytesBuilder()
	} else if idx == SLOT_DECODED {
		out = held.decoded
		held.decoded = BytesBuilder()
	} else if idx == SLOT_DEC_LINE {
		out = held.dec_line
		held.dec_line = BytesBuilder()
	} else if idx == SLOT_DCACHE_BUF {
		out = held.dcache_buf
		held.dcache_buf = BytesBuilder()
	} else {
		out = held.leftover
		held.leftover = BytesBuilder()
	}

	buf_put_slot[ServeSlotData](cell, held)
	return out
}

export fn put_bytes_slot(slots Ptr[ServeSlots], idx Int, val BytesBuilder) Void {
	cell := buf_slot_at[ServeSlotData](slot_data_ptr(slots), 1, 0)
	var held = buf_take_slot[ServeSlotData](cell)

	if idx == SLOT_OUT_BUF {
		held.out_buf = val
	} else if idx == SLOT_DECODED {
		held.decoded = val
	} else if idx == SLOT_DEC_LINE {
		held.dec_line = val
	} else if idx == SLOT_DCACHE_BUF {
		held.dcache_buf = val
	} else {
		held.leftover = val
	}

	buf_put_slot[ServeSlotData](cell, held)
}

export fn put_str_slot(slots Ptr[ServeSlots], idx Int, val String) Void {
	cell := buf_slot_at[ServeSlotData](slot_data_ptr(slots), 1, 0)
	var held = buf_take_slot[ServeSlotData](cell)

	if idx == SLOT_METHOD {
		held.method = val
	} else if idx == SLOT_PATH {
		held.path = val
	} else {
		held.query = val
	}

	buf_put_slot[ServeSlotData](cell, held)
}

export fn take_staged(slots Ptr[ServeSlots]) HttpHeaders {
	cell := buf_slot_at[ServeSlotData](slot_data_ptr(slots), 1, 0)
	var held = buf_take_slot[ServeSlotData](cell)
	out := held.staged_hdrs
	held.staged_hdrs = headers()
	buf_put_slot[ServeSlotData](cell, held)
	return out
}

export fn put_staged(slots Ptr[ServeSlots], h HttpHeaders) Void {
	cell := buf_slot_at[ServeSlotData](slot_data_ptr(slots), 1, 0)
	var held = buf_take_slot[ServeSlotData](cell)
	held.staged_hdrs = h
	buf_put_slot[ServeSlotData](cell, held)
}

export fn put_request_hdrs(slots Ptr[ServeSlots], h HttpHeaders) Void {
	cell := buf_slot_at[ServeSlotData](slot_data_ptr(slots), 1, 0)
	var held = buf_take_slot[ServeSlotData](cell)
	held.req_hdrs = h
	buf_put_slot[ServeSlotData](cell, held)
}

export fn swap_dec(var box &ServeEx, slots Ptr[ServeSlots], dec H1BodyDecoder) Void {
	box.dec_mode = dec.mode
	box.dec_state = dec.state
	box.dec_remaining = dec.remaining
	box.dec_size_len = dec.size_len
	box.dec_trailer_len = dec.trailer_len
	put_bytes_slot(slots, SLOT_DEC_LINE, dec.line)
}

export fn load_dec(box &ServeEx, slots Ptr[ServeSlots]) H1BodyDecoder {
	return H1BodyDecoder(
		mode: box.dec_mode, state: box.dec_state, remaining: box.dec_remaining,
		size_len: box.dec_size_len, trailer_len: box.dec_trailer_len,
		line: take_bytes_slot(slots, SLOT_DEC_LINE)
	)
}

export fn refresh_dcache(slots Ptr[ServeSlots], var dcache_sec &Int64) BytesBuilder {
	now := ms_serve_realtime_seconds()
	var dcache = take_bytes_slot(slots, SLOT_DCACHE_BUF)

	if dcache_sec != now or dcache.length() != 70 {
		dcache.clear()
		dcache.append_bytes("HTTP/1.1 200 OK\r\n".view_bytes())
		dcache.append_bytes(h1_format_date(now))
		dcache.append_bytes("Content-Length: ".view_bytes())
		dcache_sec = now
	}

	return dcache
}

export fn append_cached_date(
	slots Ptr[ServeSlots], var dcache_sec &Int64, var out &BytesBuilder
) Void {
	db := refresh_dcache(slots, dcache_sec)
	if db.length() == 70 { out.append_bytes(db.view(17, 54)) }
	put_bytes_slot(slots, SLOT_DCACHE_BUF, db)
}

export fn date_value_str(slots Ptr[ServeSlots], var dcache_sec &Int64) String {
	db := refresh_dcache(slots, dcache_sec)
	res := if db.length() == 70 {
		db.view(23, 52).decode_utf8() or ""
	} else {
		""
	}
	put_bytes_slot(slots, SLOT_DCACHE_BUF, db)
	return res
}

// The HTTP/2 `date` header value of the current second, formatted once.
export type H2DateCache {
	sec Int64
	cached String
}

export fn h2_date_value_str(var cache &H2DateCache) String {
	now := ms_serve_realtime_seconds()

	if cache.sec != now or cache.cached.is_empty() {
		cache.cached = h1_format_date(now).view(6, 35).decode_utf8() or ""
		cache.sec = now
	}

	return cache.cached
}

export fn status_to_error(st Int) Error {
	if st == MS_STATUS_TIMED_OUT {
		return timed_out()
	}
	if st == MS_STATUS_CANCELLED { return Error("cancelled", kind: "ECANCELED") }
	if st == MS_STATUS_CLOSED { return resource_closed() }

	return Error("I/O failed", kind: "EIO")
}

export fn body_allowed(status Int) Bool {
	return status >= 200 and status != 204 and status != 304
}

// The method tokens by the runtime's code, which starts at 1; code 0 means none.
METHOD_TOKENS List[String] := [
	"", "GET", "HEAD", "POST", "PUT", "PATCH", "DELETE", "OPTIONS", "CONNECT", "TRACE"
]

export fn method_name_from_code(code Int) String {
	at := code.to_uint64_wrapping()
	if code < 0 or at >= METHOD_TOKENS.length() { return "" }

	return METHOD_TOKENS[at].clone()
}

// Writes the bytes in `out` to the connection and returns the I/O status.
export fn write_out(rc Ptr[ServeConn]?, hold out &BytesBuilder, deadline Int) Int {
	if rc == null { return MS_STATUS_OK }
	return ms_serve_rt_conn_write_ptr(
		rc, bytes_ptr(out.view(0, out.length())), out.length(), deadline
	).to_int()
}

// Allocates the exchange of one request, or returns null when memory runs out. A
// stream of an HTTP/2 connection passes `sp`.
export fn new_serve_ex(
	rt_conn Ptr[ServeConn], sp Ptr[H2Stream]?, max_body, max_header, deadline Int
) Ptr[ServeEx]? {
	raw := ms_alloc_zeroed(c_size[ServeEx]())
	slots_raw := ms_alloc_zeroed(buf_elem_size[ServeSlotData]())
	slots_opt Ptr[ServeSlots]? := slots_raw

	if slots_opt == null {
		ms_free(raw)
		return null
	}

	ex_ptr Ptr[ServeEx] := raw
	slots Ptr[ServeSlots] := slots_opt
	buf_put_slot[ServeSlotData](
		buf_slot_at[ServeSlotData](slot_data_ptr(slots), 1, 0),
		ServeSlotData(
			out_buf: BytesBuilder(), decoded: BytesBuilder(), dec_line: BytesBuilder(),
			dcache_buf: BytesBuilder(), leftover: BytesBuilder(), method: "", path: "",
			query: "", req_hdrs: headers(), staged_hdrs: headers()
		),
	)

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
		req_blob_len: 0, use_raw_req_hdrs: 0, use_raw_target: 0, raw_path_off: 0,
		raw_path_len: 0, raw_query_off: 0, raw_query_len: 0
	))
	return ex_ptr
}

export fn free_serve_ex(ex_ptr Ptr[ServeEx]) Void {
	slots := ex_ptr.read().slots

	if slots != null {
		gone := buf_take_slot[ServeSlotData](
			buf_slot_at[ServeSlotData](slot_data_ptr(slots), 1, 0)
		)
		void gone
		ms_free(slots)
	}

	ms_free(ex_ptr)
}

// The error response for a request whose handler failed or timed out.
type ErrorPlan {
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
export fn admission_problem(rt_conn Ptr[ServeConn]) String {
	if ms_serve_rt_conn_get(rt_conn, CONN_IS_CLOSING) != 0 { return "server closed" }
	if conn_admit(rt_conn) == 0 { return "server busy" }

	return ""
}
