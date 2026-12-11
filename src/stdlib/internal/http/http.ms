import (
	Bytes from "@std/bytes.ms",
	Ptr from "@std/c.ms",

	ms_curl_transfer_head,
	ms_curl_transfer_read,
	ms_serve_rt_address_text,
	ms_serve_rt_conn_end,
	ms_serve_rt_conn_idle,
	ms_serve_rt_conn_slot,
	msstd_curl_client_get,
	msstd_curl_transfer_end from "@std/internal/abi/net.ms",
	msrt_bytes_adopt from "@std/internal/c/bytes.ms",
	text_from_c from "@std/internal/c/text.ms",
)

export extern type NativeHttpClient

export extern type NativeCurlTransfer

export extern type NativeServing

export extern type NativeWorkerSpec

export extern type NativeWorker

export extern type NativeAccepted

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

export fn curl_transfer_discard(t &NativeCurlTransfer) Void {
	msstd_curl_transfer_end(t, true)
}

export fn curl_transfer_close(t &NativeCurlTransfer) Void {
	msstd_curl_transfer_end(t, false)
}

// ms: allow_effect ffi
export fn serve_rt_address(serving &NativeServing) String {
	return text_from_c(
		(buf) => ms_serve_rt_address_text(serving, buf.pointer(), buf.length())
	)
}

// A serving connection and a slot table, both owned by the C server runtime.
export extern type ServeConn

export extern type ServeSlots

// ms: allow_effect ffi
export fn conn_admit(conn Ptr[ServeConn]) UInt8 {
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
