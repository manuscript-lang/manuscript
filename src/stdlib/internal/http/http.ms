import (
	Bytes from "@std/bytes.ms",
	CFn, CInt, CSize, ConstPtr, Ptr from "@std/c.ms",

	RawBuf from "@std/internal/abi.ms",
	msrt_bytes_adopt from "@std/internal/c/bytes.ms",
	text_from_c from "@std/internal/c/text.ms",
	NgH2State, NgSession, NgSessionCallbacks from "@std/internal/http/h2_ffi.ms",
	NativeHandle, NativeNetwork from "@std/internal/net/net.ms",
	TlsCtx from "@std/internal/tls/openssl.ms",
)

export extern type NativeHttpClient

export extern type NativeCurlTransfer

export extern type NativeServing

export extern type NativeWorkerSpec

export extern type NativeWorker

export extern type NativeAccepted

export extern fn msstd_http_client_close(handle NativeHttpClient) Void

export extern fn msstd_http_client_share(handle NativeHttpClient) NativeHttpClient

export extern fn msstd_curl_client_open(
	net NativeNetwork, limit_redirects Bool, max_redirects UInt, limit_idle Bool,
	max_idle, max_header_bytes UInt, expire_idle Bool, idle_timeout_ns Int, decompress,
	cookies Bool, roots_pem, cert_pem, key_pem String
) NativeHttpClient!

export extern fn msstd_curl_client_detach(net NativeNetwork, c NativeHttpClient) Void

// A property of the client: `which` is CLIENT_CLOSED, CLIENT_DECOMPRESS (both 0 or 1)
// or CLIENT_MAX_REDIRECTS (-1 for no limit).
extern fn msstd_curl_client_get(c NativeHttpClient, which Int) Int

export CLIENT_CLOSED Int := 0
export CLIENT_DECOMPRESS Int := 1
export CLIENT_MAX_REDIRECTS Int := 2

export fn client_is_closed(c &NativeHttpClient) Bool {
	return msstd_curl_client_get(c, CLIENT_CLOSED) != 0
}

export fn client_decompress(c &NativeHttpClient) Bool {
	return msstd_curl_client_get(c, CLIENT_DECOMPRESS) != 0
}

export fn client_max_redirects(c &NativeHttpClient) Int {
	return msstd_curl_client_get(c, CLIENT_MAX_REDIRECTS)
}

export extern fn msstd_curl_client_host_allowed(
	c NativeHttpClient, folded_host String, is_ip, ip_v6 Bool, ip_bytes Bytes
) Bool

export extern fn msstd_curl_transfer_start(
	c NativeHttpClient, method, url, host String, header_lines List[String], body Bytes,
	send_body, has_deadline Bool, deadline_ns UInt
) NativeCurlTransfer!

extern fn ms_curl_transfer_head(t NativeCurlTransfer) RawBuf

extern fn ms_curl_transfer_read(t NativeCurlTransfer, max UInt) RawBuf?!

// The raw response head, copied out of the transfer.
// ms: allow_effect ffi
export fn curl_transfer_head(t &NativeCurlTransfer) Bytes {
	raw := ms_curl_transfer_head(t)
	return msrt_bytes_adopt(raw.ptr, raw.len, raw.cap)
}

// The next body chunk (up to `max` bytes), or null once the body ends.
// ms: allow_effect ffi
export fn curl_transfer_read(t &NativeCurlTransfer, max UInt) Bytes?! {
	raw := ms_curl_transfer_read(t, max)?
	if raw == null { return ok(null) }

	return ok(msrt_bytes_adopt(raw.ptr, raw.len, raw.cap))
}

// Ends the transfer: `discard` 0 closes it and waits, 1 drops it without waiting.
extern fn msstd_curl_transfer_end(t NativeCurlTransfer, discard Bool) Void

export fn curl_transfer_discard(t &NativeCurlTransfer) Void {
	msstd_curl_transfer_end(t, true)
}

export fn curl_transfer_close(t &NativeCurlTransfer) Void {
	msstd_curl_transfer_end(t, false)
}

export extern fn msstd_serve_rt_new(
	listener NativeHandle,
	max_requests,
	max_body,
	max_response,
	max_header UInt,
	timeout_ns,
	grace_ns Int,
	tls_ctx Ptr[TlsCtx]?,
	move handler fn(Int) Int,
	conn_entry CFn[fn(Ptr[ServeConn]) Void],
	h2_drop CFn[fn(Ptr[NgH2State]) Void]
) NativeServing!

export extern fn msstd_serve_rt_spec(serving NativeServing) NativeWorkerSpec

// Copies the address the server listens on into `buf` and returns its length.
extern fn ms_serve_rt_address_text(serving NativeServing, buf Ptr[UInt8], cap UInt) UInt

// ms: allow_effect ffi
export fn serve_rt_address(serving &NativeServing) String {
	return text_from_c(
		(buf) => ms_serve_rt_address_text(serving, buf.pointer(), buf.length())
	)
}

export extern fn msstd_serve_rt_accept(serving NativeServing) NativeAccepted!

export extern fn msstd_serve_rt_worker_new(spec NativeWorkerSpec) NativeWorker!

export extern fn msstd_serve_rt_worker_adopt(
	worker NativeWorker, accepted NativeAccepted
) Void

export extern fn msstd_serve_rt_worker_close(worker NativeWorker) Void

export extern fn msstd_serve_rt_release(serving NativeServing) Void

export extern fn msstd_serve_rt_conn_hijack(conn Int) NativeHandle

export extern fn msstd_serve_rt_conn_take_hijacked(conn Int) NativeHandle?!

export extern fn ms_serve_realtime_seconds() Int

// A serving connection and a slot table, both owned by the C server runtime.
export extern type ServeConn

export extern type ServeSlots

export extern fn ms_serve_ptr_to_int[T](p ConstPtr[T]) Int

export extern fn ms_serve_int_to_ptr[T](v Int) Ptr[T]

export extern fn ms_serve_rt_conn_get(conn Ptr[ServeConn], which Int) Int

export extern fn ms_serve_rt_conn_set(conn Ptr[ServeConn], which, val Int) Void

// Takes (`on` 1, returns 0 when the server is full) or gives back (`on` 0) the
// connection's place under the server's connection limit.
extern fn ms_serve_rt_conn_slot(conn Ptr[ServeConn], on UInt8) UInt8

// ms: allow_effect ffi
export fn conn_admit(conn Ptr[ServeConn]) UInt8 {
	return ms_serve_rt_conn_slot(conn, 1)
}

// ms: allow_effect ffi
export fn conn_unadmit(conn Ptr[ServeConn]) Void {
	void ms_serve_rt_conn_slot(conn, 0)
}

// Lists (`on` 1) or unlists (`on` 0) the connection as idle; unlisting returns 1 when
// the server already took it.
extern fn ms_serve_rt_conn_idle(conn Ptr[ServeConn], on UInt8) UInt8

// ms: allow_effect ffi
export fn conn_idle_list(conn Ptr[ServeConn]) Void {
	void ms_serve_rt_conn_idle(conn, 1)
}

// ms: allow_effect ffi
export fn conn_idle_unlist(conn Ptr[ServeConn]) UInt8 {
	return ms_serve_rt_conn_idle(conn, 0)
}

export extern fn ms_serve_rt_conn_handshake(conn Ptr[ServeConn], timeout_ns Int) UInt8

export extern fn msstd_serve_rt_conn_unread(conn Ptr[ServeConn]) Bytes

export extern fn ms_serve_rt_conn_consume(conn Ptr[ServeConn], n UInt) Void

export extern fn ms_serve_rt_conn_fill(conn Ptr[ServeConn], deadline_ns Int) UInt8

export extern fn ms_serve_rt_conn_write_ptr(
	conn Ptr[ServeConn], ptr ConstPtr[UInt8]?, len UInt, deadline_ns Int
) UInt8

// Ends the connection: `close` 0 shuts down its write side, 1 closes it.
extern fn ms_serve_rt_conn_end(conn Ptr[ServeConn], close Bool) Void

// ms: allow_effect ffi
export fn conn_shutdown_write(conn Ptr[ServeConn]) Void {
	ms_serve_rt_conn_end(conn, false)
}

// ms: allow_effect ffi
export fn conn_close(conn Ptr[ServeConn]) Void {
	ms_serve_rt_conn_end(conn, true)
}

export extern fn ms_serve_rt_call_handler(
	conn Ptr[ServeConn], exchange_addr, deadline_ns Int, watch_peer UInt8
) Int32

export extern fn ms_serve_slots_new() Ptr[ServeSlots]?

export extern fn ms_serve_slots_free(slots Ptr[ServeSlots]?) Void

// Swaps `val` with the value in cell `idx` of `slots` (SLOT_* in http/serve_types.ms),
// whose cell holds a value of `val`'s type.
export extern fn msrt_serve_slot_swap[T](
	slots Ptr[ServeSlots], idx Int, var val &T
) Void

export extern fn msstd_serve_copy_str(src ConstPtr[UInt8], len UInt) String

export extern fn ms_serve_rt_conn_take_h2(conn Ptr[ServeConn]) Ptr[NgH2State]?

export extern fn ms_serve_rt_conn_set_h2_state(
	conn Ptr[ServeConn], session Ptr[NgH2State]?, ng_session Ptr[NgSession]?,
	writer_token UInt64
) Void

export extern fn ms_serve_rt_spawn[T](
	entry CFn[fn(Ptr[T]) Void],
	arg Ptr[T],
	detached UInt8,
) UInt64

export extern fn ms_task_cancel(handle UInt64) Void

export extern fn ms_serve_rt_task_join(handle UInt64) Void

export extern fn ms_token_new(flags UInt32) UInt64

export extern fn ms_serve_rt_token_park_at(token UInt64, deadline_ns Int) Int32

export extern fn ms_token_post(id, value UInt64) Void

export extern fn ms_token_free(id UInt64) CInt

export extern fn msrt_shield_enter() Void

export extern fn msrt_shield_exit() Void

export extern fn ms_serve_h2_set_on_header(
	callbacks Ptr[NgSessionCallbacks],
	cb CFn[
		fn(
			Ptr[NgH2State], Int32, ConstPtr[UInt8], CSize, ConstPtr[UInt8], CSize
		) CInt
	],
) Void

// The scheduler threads the runtime starts at most.
export extern fn msrt_runtime_limit() Int
