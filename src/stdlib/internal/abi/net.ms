// ms: allow_effect ffi

// Every native of the net domain that Manuscript code calls: the one place these C
// functions are declared.

import (
	Bytes from "@std/bytes.ms",
	CFn, CInt, ConstPtr, Ptr from "@std/c.ms",
	Cidr, IpAddress from "@std/net/ip.ms",
	Datagram from "@std/net/net.ms",
	Duration from "@std/time.ms",

	H2Session,
	MsBuf,
	MsCertInfo,
	MsH2Event,
	MsH2Field,
	MsTlsInfo,
	NativeUrl,
	TlsCtx from "@std/internal/abi/types.ms",
	NativeAccepted,
	NativeCurlTransfer,
	NativeHttpClient,
	NativeServing,
	NativeWorker,
	NativeWorkerSpec,
	ServeConn,
	ServeSlots from "@std/internal/http/http.ms",
	NativeHandle, NativeNetwork from "@std/internal/net/net.ms",
	WsMutex from "@std/internal/ws/shared.ms",
)

export extern fn ms_h2_session_new(max_header_bytes Int) Ptr[H2Session]?

export extern fn ms_h2_session_free(session Ptr[H2Session]) Void

export extern fn ms_h2_recv(session Ptr[H2Session], data Bytes) Int

export extern fn ms_h2_events(session Ptr[H2Session]) List[MsH2Event]!

export extern fn ms_h2_take_fields(session Ptr[H2Session], stream Int) List[MsH2Field]!

export extern fn ms_h2_inbox_len(session Ptr[H2Session], stream Int) UInt

export extern fn ms_h2_read(session Ptr[H2Session], stream Int, max UInt) Bytes

export extern fn ms_h2_consume(session Ptr[H2Session], stream Int, n UInt) Void

export extern fn ms_h2_window_available(session Ptr[H2Session], stream Int) Int

export extern fn ms_h2_want_write(session Ptr[H2Session]) Bool

export extern fn ms_h2_submit_head(
	session Ptr[H2Session], stream Int, fields List[MsH2Field], has_body Bool
) Bool

export extern fn ms_h2_write_data(session Ptr[H2Session], stream Int, data Bytes) Bool

export extern fn ms_h2_finish(session Ptr[H2Session], stream Int) Void

export extern fn ms_h2_submit_rst(session Ptr[H2Session], stream, error Int) Void

export extern fn ms_h2_submit_goaway(
	session Ptr[H2Session], last_stream, error Int
) Void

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
export extern fn msstd_curl_client_get(c NativeHttpClient, which Int) Int

export extern fn msstd_curl_client_host_allowed(
	c NativeHttpClient, folded_host String, is_ip, ip_v6 Bool, ip_bytes Bytes
) Bool

export extern fn msstd_curl_transfer_start(
	c NativeHttpClient, method, url, host String, header_lines List[String], body Bytes,
	send_body, has_deadline Bool, deadline_ns UInt
) NativeCurlTransfer!

export extern fn ms_curl_transfer_head(t NativeCurlTransfer) MsBuf

export extern fn ms_curl_transfer_read(t NativeCurlTransfer, max UInt) MsBuf?!

// Ends the transfer: `discard` 0 closes it and waits, 1 drops it without waiting.
export extern fn msstd_curl_transfer_end(t NativeCurlTransfer, discard Bool) Void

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
	conn_entry CFn[fn(Ptr[ServeConn]) Void]
) NativeServing!

export extern fn msstd_serve_rt_spec(serving NativeServing) NativeWorkerSpec

// Copies the address the server listens on into `buf` and returns its length.
export extern fn ms_serve_rt_address_text(
	serving NativeServing, buf Ptr[UInt8], cap UInt
) UInt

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

export extern fn ms_serve_ptr_to_int[T](p ConstPtr[T]) Int

export extern fn ms_serve_int_to_ptr[T](v Int) Ptr[T]

export extern fn ms_serve_rt_conn_get(conn Ptr[ServeConn], which Int) Int

export extern fn ms_serve_rt_conn_set(conn Ptr[ServeConn], which, val Int) Void

// Takes (`on` 1, returns 0 when the server is full) or gives back (`on` 0) the
// connection's place under the server's connection limit.
export extern fn ms_serve_rt_conn_slot(conn Ptr[ServeConn], on UInt8) UInt8

// Lists (`on` 1) or unlists (`on` 0) the connection as idle; unlisting returns 1 when
// the server already took it.
export extern fn ms_serve_rt_conn_idle(conn Ptr[ServeConn], on UInt8) UInt8

export extern fn ms_serve_rt_conn_handshake(conn Ptr[ServeConn], timeout_ns Int) UInt8

export extern fn msstd_serve_rt_conn_unread(conn Ptr[ServeConn]) Bytes

export extern fn ms_serve_rt_conn_consume(conn Ptr[ServeConn], n UInt) Void

export extern fn ms_serve_rt_conn_fill(conn Ptr[ServeConn], deadline_ns Int) UInt8

export extern fn ms_serve_rt_conn_write_ptr(
	conn Ptr[ServeConn], ptr ConstPtr[UInt8]?, len UInt, deadline_ns Int
) UInt8

// Ends the connection: `close` 0 shuts down its write side, 1 closes it.
export extern fn ms_serve_rt_conn_end(conn Ptr[ServeConn], close Bool) Void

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

export extern fn ms_serve_rt_conn_take_h2(conn Ptr[ServeConn]) Ptr[H2Session]?

export extern fn ms_serve_rt_conn_set_h2_state(
	conn Ptr[ServeConn], session Ptr[H2Session]?, writer_token UInt64
) Void

// Writes the session's next output to the connection: 1 wrote, 0 nothing to send, -1
// the session failed, -2 the write failed.
export extern fn ms_h2_send_pending(
	session Ptr[H2Session], conn Ptr[ServeConn], deadline_ns Int
) Int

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

// The scheduler threads the runtime starts at most.
export extern fn msrt_runtime_limit() Int

export extern fn ms_url_parse(text String) NativeUrl!

export extern fn ms_url_resolve(base NativeUrl, location Bytes) NativeUrl!

export extern fn ms_url_clone(url NativeUrl) NativeUrl

export extern fn ms_url_part(url NativeUrl, part Int, default_port Bool) String

export extern fn msstd_net_codecs_ready() CInt

export extern fn msstd_net_set_ip_codecs(
	pi,
	pc CFn[fn(ConstPtr[UInt8]?, Int64, Ptr[UInt8]) CInt],
	ti,
	tc CFn[fn(ConstPtr[UInt8], Ptr[UInt8]) CInt],
) Void

export extern fn msstd_net_ip_new(raw Bytes) IpAddress

export extern fn msstd_net_cidr_new(raw Bytes) Cidr

// Copies the 18 raw bytes of an address or a CIDR into `buf`.
export extern fn ms_net_ip_raw(obj IpAddress, buf Ptr[UInt8]) Void

export extern fn ms_net_cidr_raw(obj Cidr, buf Ptr[UInt8]) Void

export extern fn msstd_net_network() NativeNetwork

// Another handle to the same network; the network lives until its last handle is
// released.
export extern fn msstd_net_network_share(net NativeNetwork) NativeNetwork

export extern fn msstd_net_handle_share(handle NativeHandle) NativeHandle

// Another handle on the same socket that does not count as an end: dropping it leaves
// the socket open.
export extern fn msstd_net_handle_alias(handle NativeHandle) NativeHandle

export extern fn msstd_net_handle_close(handle NativeHandle) Void

export extern fn msstd_net_handle_close_if_last(handle NativeHandle) Void

// Copies the handle's local (`which` 0) or peer (1) address text into `buf` and returns
// its length. Plain C ABI: C fills the buffer, Manuscript builds the `String`.
export extern fn ms_net_handle_text(
	handle NativeHandle, which CInt, buf Ptr[UInt8], cap UInt
) UInt

export extern fn msstd_net_connection_is_closed(handle NativeHandle) Bool

// Reads at most `cap` bytes into `dst`; `null` is the end of the stream. A plain C ABI
// call: Manuscript allocates the buffer and builds the `Bytes`.
export extern fn ms_net_read_into(
	handle NativeHandle, timeout Duration?, dst Ptr[UInt8], cap UInt
) UInt?!

export extern fn msstd_net_connection_shutdown_write(handle NativeHandle) Void!

export extern fn msstd_net_connection_write_bytes(
	handle NativeHandle, data Bytes, timeout Duration?
) Void!

export extern fn msstd_net_datagram_receive(
	handle NativeHandle, max_bytes UInt?, timeout Duration?
) Datagram!

export extern fn msstd_net_datagram_send_ip(
	handle NativeHandle, data Bytes, ip String, port Int, is_v6 Bool, timeout Duration?
) Void!

export extern fn msstd_net_listen_ip(
	ip String, port Int, is_v6, any_host Bool
) NativeHandle!

export extern fn msstd_net_listener_accept(
	handle NativeHandle, timeout Duration?
) NativeHandle!

// Another handle on the same listener, for a promise that accepts on it; dropping it
// leaves the listener open.
// Waits for the next connection and returns its socket handle without wrapping it, for
// `msstd_net_connection_adopt` on any thread. A TLS listener fails.
export extern fn msstd_net_listener_accept_raw(
	handle NativeHandle, timeout Duration?
) Int!

// Closes a socket handle `accept_raw` returned that was never adopted.
export extern fn msstd_net_pending_release(raw Int) Void

// Wraps a socket handle `accept_raw` returned as a connection owned by the calling
// thread.
export extern fn msstd_net_connection_adopt(raw Int) NativeHandle!

export extern fn msstd_net_network_close(net NativeNetwork) Void

// A flag of the network: `which` is NETWORK_OPEN, NETWORK_RESTRICTED or
// NETWORK_ALLOW_LISTEN.
export extern fn msstd_net_network_flag(net NativeNetwork, which Int) Bool

// Copies the network's resolver text into `buf` and returns its length.
export extern fn ms_net_network_resolver_text(
	net NativeNetwork, buf Ptr[UInt8], cap UInt
) UInt

export extern fn msstd_net_network_allows_host(
	net NativeNetwork, folded_host String, is_ip, ip_v6 Bool, ip_bytes Bytes
) Bool

export extern fn msstd_net_network_allows_ip(
	net NativeNetwork, ip_v6 Bool, ip_bytes Bytes
) Bool

export extern fn msstd_net_network_restrict(
	net NativeNetwork, folded_hosts List[String], packed_cidrs Bytes, allow_listen Bool
) NativeNetwork!

export extern fn msstd_net_network_with_resolver(
	net NativeNetwork, address String
) NativeNetwork!

export extern fn msstd_net_network_dial(
	net NativeNetwork, target String, port Int, timeout Duration?
) NativeHandle!

// Binds a listener or, with the datagram bit of `flags`, a datagram socket.
export extern fn msstd_net_network_bind(
	net NativeNetwork, target String, port Int, flags UInt8
) NativeHandle!

export extern fn msstd_net_network_lookup_sys(
	net NativeNetwork, name String, family Int, max_records UInt?, timeout Duration?
) List[String]!

export extern fn msstd_net_tls_upgrade(
	handle NativeHandle, ctx Ptr[TlsCtx], server_name String, consume_old Bool,
	timeout Duration?
) NativeHandle!

export extern fn ms_tls_ctx_build(
	server Bool, certificate_pem, private_key_pem, roots_pem String,
	require_client_certificate Bool, alpn Bytes
) Ptr[TlsCtx]?

export extern fn ms_tls_info(conn NativeHandle, var info &MsTlsInfo) Bool

export extern fn ms_net_tls_ctx_release(ctx Ptr[TlsCtx]?) Void

export extern fn ms_net_listener_set_tls(listener NativeHandle, ctx Ptr[TlsCtx]?) Void

export extern fn ms_cert_describe(der Bytes, var info &MsCertInfo) Bool

export extern fn ms_cert_verify(
	chain, roots List[Bytes], server_name String, now Int
) Bool

export extern fn ms_http_mutex_new() Ptr[WsMutex]?

export extern fn ms_http_mutex_free(mutex Ptr[WsMutex]) Void

export extern fn ms_ws_lock(mutex Ptr[WsMutex]) Void

export extern fn ms_ws_unlock(mutex Ptr[WsMutex]) Void

// Windows only: the DNS servers of the host.
export extern type WinIpAddrString {
	next Ptr[WinIpAddrString]?
	b0, b1, b2, b3, b4, b5, b6, b7 UInt8
	b8, b9, b10, b11, b12, b13, b14, b15 UInt8
}

// Prefix of Windows FIXED_INFO ending at DnsServerList (offset 272 on 64-bit Windows):
// HostName[132] (33 UInt32) + DomainName[132] (33 UInt32) = 264 bytes + 8B
// CurrentDnsServer = 272B.
export extern type WinFixedInfoHead {
	h0, h1, h2, h3, h4, h5, h6, h7, h8, h9, h10, h11, h12, h13, h14, h15 UInt32
	h16, h17, h18, h19, h20, h21, h22, h23, h24, h25, h26, h27, h28, h29, h30, h31, h32 UInt32
	d0, d1, d2, d3, d4, d5, d6, d7, d8, d9, d10, d11, d12, d13, d14, d15 UInt32
	d16, d17, d18, d19, d20, d21, d22, d23, d24, d25, d26, d27, d28, d29, d30, d31, d32 UInt32
	current_dns Ptr[WinIpAddrString]?
	dns_list WinIpAddrString
}

export extern fn GetNetworkParams(info Ptr[WinFixedInfoHead]?, len Ptr[UInt32]) UInt32
