import (
	Bytes, BytesBuilder from "@std/bytes.ms",
	CFn, CInt, CSize, ConstPtr, Ptr from "@std/c.ms",

	NativeConnection, NativeListener, NativeNetwork from "@std/internal/net.ms",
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
	net NativeNetwork,
	limit_redirects Bool,
	max_redirects Int,
	limit_idle Bool,
	max_idle,
	max_header_bytes Int,
	expire_idle Bool,
	idle_timeout_ns Int,
	decompress,
	cookies Bool,
	roots_pem,
	cert_pem,
	key_pem String,
) NativeHttpClient!

export extern fn msstd_curl_client_detach(net NativeNetwork, c NativeHttpClient) Void

export extern fn msstd_curl_client_is_closed(c NativeHttpClient) Bool

export extern fn msstd_curl_client_host_allowed(
	c NativeHttpClient,
	folded_host String,
	is_ip,
	ip_v6 Bool,
	ip_bytes Bytes,
) Bool

export extern fn msstd_curl_client_max_redirects(c NativeHttpClient) Int

export extern fn msstd_curl_client_decompress(c NativeHttpClient) Bool

export extern fn msstd_curl_transfer_start(
	c NativeHttpClient,
	method,
	url,
	host String,
	header_lines List[String],
	body Bytes,
	send_body,
	has_deadline Bool,
	deadline_ns Int,
) NativeCurlTransfer!

export extern fn msstd_curl_transfer_head(t NativeCurlTransfer) Bytes

export extern fn msstd_curl_transfer_read(t NativeCurlTransfer, max Int) Bytes?!

export extern fn msstd_curl_transfer_discard(t NativeCurlTransfer) Void

export extern fn msstd_curl_transfer_close(t NativeCurlTransfer) Void

export extern fn msstd_serve_rt_new(
	listener NativeListener,
	max_requests,
	max_body,
	max_response,
	max_header,
	timeout_ns,
	grace_ns Int,
	tls_ctx Ptr[Void],
	move handler fn(Int) Int,
	conn_entry,
	h2_drop CFn[fn(Ptr[Void]) Void]
) NativeServing!

export extern fn msstd_serve_rt_spec(serving NativeServing) NativeWorkerSpec

export extern fn msstd_serve_rt_address(serving NativeServing) String

export extern fn msstd_serve_rt_accept(serving NativeServing) NativeAccepted!

export extern fn msstd_serve_rt_worker_new(spec NativeWorkerSpec) NativeWorker!

export extern fn msstd_serve_rt_worker_adopt(
	worker NativeWorker,
	accepted NativeAccepted,
) Void

export extern fn msstd_serve_rt_worker_close(worker NativeWorker) Void

export extern fn msstd_serve_rt_release(serving NativeServing) Void

export extern fn msstd_serve_rt_conn_hijack(conn Int) NativeConnection

export extern fn msstd_serve_rt_conn_take_hijacked(conn Int) NativeConnection?!

export extern fn ms_serve_realtime_seconds() Int

export extern fn ms_serve_deadline_after(timeout_ns Int) Int

export extern fn ms_serve_ptr_to_int(p ConstPtr[Void]) Int

export extern fn ms_serve_int_to_ptr(v Int) Ptr[Void]

export extern fn ms_serve_rt_conn_get(conn Ptr[Void], which Int) Int

export extern fn ms_serve_rt_conn_set(conn Ptr[Void], which, val Int) Void

export extern fn ms_serve_rt_conn_admit(conn Ptr[Void]) UInt8

export extern fn ms_serve_rt_conn_unadmit(conn Ptr[Void]) Void

export extern fn ms_serve_rt_conn_idle_list(conn Ptr[Void]) Void

export extern fn ms_serve_rt_conn_idle_unlist(conn Ptr[Void]) UInt8

export extern fn ms_serve_rt_conn_handshake(conn Ptr[Void], timeout_ns Int) UInt8

export extern fn msstd_serve_rt_conn_unread(conn Ptr[Void]) Bytes

export extern fn ms_serve_rt_conn_consume(conn Ptr[Void], n Int) Void

export extern fn ms_serve_rt_conn_fill(conn Ptr[Void], deadline_ns Int) UInt8

export extern fn ms_serve_rt_conn_write_ptr(
	conn Ptr[Void],
	ptr ConstPtr[UInt8]?,
	len,
	deadline_ns Int,
) UInt8

export extern fn ms_serve_rt_conn_shutdown_write(conn Ptr[Void]) Void

export extern fn ms_serve_rt_conn_drain_peer(conn Ptr[Void]) Void

export extern fn ms_serve_rt_conn_close(conn Ptr[Void]) Void

export extern fn ms_serve_rt_call_handler(
	conn Ptr[Void],
	exchange_addr,
	deadline_ns Int,
	watch_peer UInt8,
) Int32

export extern fn ms_serve_slots_new() Ptr[Void]?

export extern fn ms_serve_slots_free(slots Ptr[Void]?) Void

export extern fn msstd_serve_slot_swap_bb(
	slots Ptr[Void],
	idx Int,
	var val BytesBuilder,
) Void

export extern fn msstd_serve_slot_swap_ints(
	slots Ptr[Void],
	idx Int,
	var val List[Int],
) Void

export extern fn msstd_serve_slot_swap_str(
	slots Ptr[Void],
	idx Int,
	var val String,
) Void

export extern fn msstd_serve_slot_clone_bb(slots Ptr[Void], idx Int) BytesBuilder

export extern fn msstd_serve_slot_clone_ints(slots Ptr[Void], idx Int) List[Int]

export extern fn msstd_serve_slot_clone_str(slots Ptr[Void], idx Int) String

export extern fn msstd_serve_copy_bb(src Ptr[Void], len Int) BytesBuilder

export extern fn msstd_serve_copy_ints(src Ptr[Void], len Int) List[Int]

export extern fn msstd_serve_copy_str(src Ptr[Void], len Int) String

export extern fn ms_serve_rt_conn_take_h2(conn Ptr[Void]) Ptr[Void]?

export extern fn ms_serve_rt_conn_set_h2_state(
	conn,
	session,
	ng_session Ptr[Void]?,
	writer_token UInt64,
) Void

export extern fn ms_serve_rt_spawn(
	entry CFn[fn(Ptr[Void]) Void],
	arg Ptr[Void],
	detached UInt8,
) UInt64

export extern fn ms_serve_rt_task_cancel(handle UInt64) Void

export extern fn ms_serve_rt_task_join(handle UInt64) Void

export extern fn ms_serve_rt_token_new() UInt64

export extern fn ms_serve_rt_token_park_at(token UInt64, deadline_ns Int) Int32

export extern fn ms_serve_rt_token_post(token UInt64) Void

export extern fn ms_serve_rt_token_free(token UInt64) Void

export extern fn ms_serve_rt_shield_enter() Void

export extern fn ms_serve_rt_shield_exit() Void

export extern fn ms_serve_h2_set_on_header(
	callbacks Ptr[Void],
	cb CFn[
		fn(
			Ptr[Void],
			Int32,
			ConstPtr[UInt8],
			CSize,
			ConstPtr[UInt8],
			CSize,
		) CInt
	],
) Void

// The scheduler threads the runtime starts at most.
export extern fn msrt_runtime_limit() Int
