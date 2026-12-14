// ms: allow_effect ffi

import (
	Bytes, BytesBuilder from "@std/bytes.ms",
	Ptr, bytes_ptr from "@std/c.ms",
	HttpHeaders, headers from "@std/net/http.ms",

	ms_curl_transfer_free, ms_curl_transfer_read, ms_http_client_free,
	ms_serve_int_to_ptr, ms_serve_realtime_seconds, ms_serve_rt_address_text,
	ms_serve_rt_conn_consume, ms_serve_rt_conn_end, ms_serve_rt_conn_fill,
	ms_serve_rt_conn_get, ms_serve_rt_conn_idle, ms_serve_rt_conn_set,
	ms_serve_rt_conn_slot, ms_serve_rt_conn_write_ptr, ms_serve_rt_serving_free,
	ms_serve_rt_spec_free, ms_serve_rt_spec_retain, ms_serve_rt_worker_free,
	msstd_curl_client_get, msstd_curl_transfer_end,
	msstd_net_pending_release from "@std/internal/abi/net.ms",
	ms_token_free, ms_token_post from "@std/internal/abi/runtime.ms",
	MS_STATUS_CANCELLED, MS_STATUS_CLOSED, MS_STATUS_OK,
	MS_STATUS_TIMED_OUT from "@std/internal/abi/status.ms",
	H2Session from "@std/internal/abi/types.ms",
	count_of from "@std/internal/c/int.ms",
	bytes_to_text, ms_alloc_zeroed, ms_free from "@std/internal/c/memory.ms",
	H1BodyDecoder, H1_BODY_NONE, h1_body_new from "@std/internal/http/h1_body.ms",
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

// The next body chunk (up to `max` bytes), or null once the body ends.
// ms: allow_effect ffi
export fn curl_transfer_read(t &NativeCurlTransfer, max UInt) Bytes?! {
	return ms_curl_transfer_read(t.raw, max)
}

export fn curl_transfer_discard(t &NativeCurlTransfer) Void {
	msstd_curl_transfer_end(t.raw, true)
}

export fn curl_transfer_close(t &NativeCurlTransfer) Void {
	msstd_curl_transfer_end(t.raw, false)
}

// ms: allow_effect ffi
export fn serve_rt_address(serving &NativeServing) String {
	return bytes_to_text(ms_serve_rt_address_text(serving.raw))
}

// A serving connection owned by the C server runtime.
export extern type ServeConn

export DRAIN_LIMIT UInt := 262144
export CONN_MAX_BODY := 1
CONN_MAX_RESPONSE := 2
export CONN_MAX_HEADER := 3
export CONN_TIMEOUT_NS := 4
CONN_HAS_TLS := 6
export CONN_IS_H2 := 7
export CONN_IS_CLOSING := 9
CONN_EOF := 10
CONN_CANCELLED := 11
export CONN_H2_HANDED := 13
export CONN_UNREAD_LEN := 14
export CONN_SET_IDLE := 0
export CONN_SET_H2_WRITER_PARKED := 1
export CONN_SET_H2_ACTIVE_STREAMS := 2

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

// All per-request state of one HTTP/1 or HTTP/2 exchange.
export type ServeEx {
	rt_conn Ptr[ServeConn]?
	h2_stream Ptr[H2Stream]?
	out_buf, decoded, dcache_buf, leftover BytesBuilder = BytesBuilder()
	dec H1BodyDecoder = h1_body_new(H1_BODY_NONE, 0)
	method, path, query String = ""
	req_hdrs, staged_hdrs HttpHeaders = headers()
	method_code Int = 0
	minor Int = 1
	decoded_pos UInt = 0
	dcache_sec, deadline_ns, max_response, max_body, max_header Int = -1
	resp_written, body_read UInt = 0
	status, ws_shared Int = 0
	has_tls, is_h2, is_head, keep_alive, expect_continue, continue_sent, headers_sent, response_started, response_complete, response_closed, chunked_out, upgraded, upgrade_rejected, body_bad, body_oversized, response_oversized, use_raw_req_hdrs, use_raw_target Bool = false
	req_blob_addr Int = 0
	req_blob_len, raw_path_off, raw_path_len, raw_query_off, raw_query_len UInt = 0
}

export fn new_serve_ex(
	rt_conn Ptr[ServeConn], sp Ptr[H2Stream]?, max_body, max_header, deadline Int
) ServeEx {
	is_h2 := sp != null
	return ServeEx(
		rt_conn: rt_conn, h2_stream: sp, minor: if is_h2 { 0 } else { 1 }, is_h2: is_h2,
		has_tls: ms_serve_rt_conn_get(rt_conn, CONN_HAS_TLS) != 0,
		deadline_ns: deadline, max_body: max_body,
		max_response: ms_serve_rt_conn_get(rt_conn, CONN_MAX_RESPONSE),
		max_header: max_header
	)
}

export fn alloc_ex_slot() Ptr[ServeEx] {
	raw := ms_alloc_zeroed(buf_elem_size[ServeEx]())
	p Ptr[ServeEx] := raw
	return p
}

export fn free_ex_slot(slot Ptr[ServeEx]) Void {
	ms_free(slot)
}

export fn ex_slot_from_addr(addr Int) Ptr[ServeEx] {
	return ms_serve_int_to_ptr(addr)
}

export fn ex_view(addr Int) &ServeEx {
	return buf_view_at[ServeEx](ex_slot_from_addr(addr), 1, 0)
}

export fn take_ex(slot Ptr[ServeEx]) ServeEx {
	return buf_take_slot[ServeEx](buf_slot_at[ServeEx](slot, 1, 0))
}

export fn put_ex(slot Ptr[ServeEx], ex ServeEx) Void {
	buf_put_slot[ServeEx](buf_slot_at[ServeEx](slot, 1, 0), ex)
}

export fn serve_addr_to_int(a UInt64) Int {
	return a.to_int_wrapping()
}

export fn wait_conn_input(
	rt_conn Ptr[ServeConn], idle Bool, deadline Int, var taken &Bool
) Int {
	if idle {
		ms_serve_rt_conn_set(rt_conn, CONN_SET_IDLE, 1)
		void ms_serve_rt_conn_idle(rt_conn, 1)
	}

	fst := ms_serve_rt_conn_fill(rt_conn, deadline).to_int()

	if idle and ms_serve_rt_conn_idle(rt_conn, 0) != 0 {
		taken = true
		return MS_STATUS_CLOSED
	}

	if idle { ms_serve_rt_conn_set(rt_conn, CONN_SET_IDLE, 0) }
	return fst
}

export fn serve_deadline_after(t Int) Int {
	if t < 0 { return -1 }

	now := clamp_int(monotonic_ns())
	if t >= 9223372036854775807 - now { return 9223372036854775807 }

	return now + t
}

export fn serve_drain_peer(c Ptr[ServeConn]) Void {
	if ms_serve_rt_conn_get(c, CONN_CANCELLED) != 0 { return }

	ms_serve_rt_conn_end(c, false)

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
	if token != 0 { ms_token_post(token) }
}

export fn serve_token_free(token UInt64) Void {
	if token != 0 { ms_token_free(token) }
}

// Refreshes the cached `Date: ... GMT\r\n` line when the second changes.
fn refresh_dcache(var dcache &BytesBuilder, var dcache_sec &Int) Void {
	now := ms_serve_realtime_seconds()

	if dcache_sec != now or dcache.length() != 37 {
		dcache.clear()
		dcache.append_bytes(h1_format_date(now))
		dcache_sec = now
	}
}

export fn append_cached_date(
	var dcache &BytesBuilder, var dcache_sec &Int, var out &BytesBuilder
) Void {
	refresh_dcache(dcache, dcache_sec)
	out.append_bytes(dcache.view(0, dcache.length()))
}

export fn date_value_str(var ex &ServeEx) String {
	refresh_dcache(ex.dcache_buf, ex.dcache_sec)
	if ex.dcache_buf.length() == 37 {
		return ex.dcache_buf.view(6, 35).decode_utf8() or ""
	}

	return ""
}

export fn status_to_error(st Int) Error {
	if st == MS_STATUS_TIMED_OUT { return timed_out() }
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

// The error response for a request whose handler failed or timed out.
type ErrorPlan {
	status Int
	reason String
	force_close Bool = false
}

export fn error_plan(ex &ServeEx, timed Bool) ErrorPlan {
	if timed { return ErrorPlan(status: 504, reason: "request failed") }
	if ex.body_bad {
		return ErrorPlan(
			status: 400, reason: "malformed request body", force_close: true
		)
	}
	if ex.body_oversized {
		return ErrorPlan(status: 413, reason: "invalid or oversized request body")
	}

	return ErrorPlan(status: 500, reason: "request failed")
}

// Why the connection cannot take another request, or empty after admitting it.
export fn admission_problem(rt_conn Ptr[ServeConn]) String {
	if ms_serve_rt_conn_get(rt_conn, CONN_IS_CLOSING) != 0 { return "server closed" }
	if ms_serve_rt_conn_slot(rt_conn, 1) == 0 { return "server busy" }

	return ""
}
