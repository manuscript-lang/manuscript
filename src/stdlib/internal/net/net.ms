// ms: allow_effect ffi

import (
	Bytes, BytesBuilder from "@std/bytes.ms",
	Ptr, list_ptr from "@std/c.ms",
	TlsInfo, TlsOptions from "@std/net/tls.ms",
	Duration, nanoseconds from "@std/time.ms",

	ms_net_handle_free, ms_net_handle_text, ms_net_listener_set_tls,
	ms_net_network_free, ms_net_read_into, ms_net_tls_ctx_release, ms_tls_ctx_build,
	ms_tls_info, msstd_net_handle_close, msstd_net_network, msstd_net_network_is_open,
	msstd_net_tls_upgrade from "@std/internal/abi/net.ms",
	MsTlsInfo, TlsCtx from "@std/internal/abi/types.ms",
	msrt_bytes_buffer, msrt_list_into_bytes,
	text_from_c from "@std/internal/c/memory.ms",
	net_connect, net_listen from "@std/internal/net/rt.ms",
	invalid_input from "@std/internal/runtime/errors.ms",
	clamp_int, monotonic_ns, nanos_left from "@std/internal/time/clock.ms",
)

// A socket handle: one native type for a connection, a datagram socket and a listener,
// so each handle operation (`msstd_net_handle_*`) is one native.
export extern type NativeHandleRaw

export type NativeHandle {
	raw Ptr[NativeHandleRaw]?
}

// ms: allow_effect ffi
fn move NativeHandle.drop() Void {
	ms_net_handle_free(self.raw)
}

export extern type NativeNetworkRaw

export type NativeNetwork {
	raw Ptr[NativeNetworkRaw]?
}

// ms: allow_effect ffi
fn move NativeNetwork.drop() Void {
	ms_net_network_free(self.raw)
}

// ms: allow_effect ffi
export fn net_network() NativeNetwork {
	return NativeNetwork(raw: msstd_net_network())
}

// ms: allow_effect ffi
export fn net_handle_address(handle &NativeHandle) String {
	return text_from_c(
		(buf) => ms_net_handle_text(handle.raw, 0, buf.pointer(), buf.length())
	)
}

// ms: allow_effect ffi
export fn net_connection_peer_address(handle &NativeHandle) String {
	return text_from_c(
		(buf) => ms_net_handle_text(handle.raw, 1, buf.pointer(), buf.length())
	)
}

// The next chunk of at most `max_bytes` (64 KiB when not given), or null at the end of
// the stream.
// ms: allow_effect ffi
export fn net_connection_read(
	handle &NativeHandle, max_bytes UInt?, timeout Duration?
) Bytes?! {
	cap := max_bytes or READ_CHUNK
	var buf = msrt_bytes_buffer(if cap < READ_CHUNK { cap } else { READ_CHUNK })
	room := buf.length()
	got := ms_net_read_into(handle.raw, timeout, list_ptr(buf), room)?
	if got == null { return ok(null) }

	buf.truncate(got)
	return ok(msrt_list_into_bytes(buf))
}

READ_CHUNK UInt := 65536

export fn network_is_open(net &NativeNetwork) Bool {
	return msstd_net_network_is_open(net.raw)
}

fn usable_name(name &String) Bool {
	raw := name.view_bytes()
	return not raw.is_empty() and raw.index_of_byte(0) == null
}

export type TlsCtxGuard {
	ctx Ptr[TlsCtx]?
}

fn move TlsCtxGuard.close() Void! {
	ctx := self.ctx
	self.ctx = null
	if ctx != null { ms_net_tls_ctx_release(ctx) }
}

fn var TlsCtxGuard.take() Ptr[TlsCtx]? {
	ctx := self.ctx
	self.ctx = null
	return ctx
}

type TlsConnGuard {
	conn NativeHandle
	close_on_drop Bool
}

fn move TlsConnGuard.close() Void! {
	if self.close_on_drop {
		msstd_net_handle_close(self.conn.raw)
	}
}

fn encode_alpn(names &List[String]) Bytes? {
	var total UInt = 0
	var out = BytesBuilder()

	for name in names {
		raw := name.view_bytes()
		n := raw.length()
		if n == 0 or n > 255 or total > 65535 - 1 - n { return null }

		out.append(n.to_uint8_wrapping())
		out.append_bytes(raw)
		total += 1 + n
	}

	return out.build()
}

// The wire form of the ALPN names, empty for none, or null when a name is unusable.
fn alpn_wire(options &TlsOptions) Bytes? {
	if options.alpn.is_empty() { return Bytes() }
	return encode_alpn(options.alpn)
}

export fn tls_build_ctx(server Bool, options &TlsOptions) Ptr[TlsCtx]? {
	wire := alpn_wire(options)
	if wire == null { return null }

	return ms_tls_ctx_build(
		server, options.certificate_pem, options.private_key_pem, options.roots_pem,
		options.require_client_certificate, wire
	)
}

// The TLS details of `handle`; null for a plain connection.
export fn tls_info_of(handle &NativeHandle) TlsInfo? {
	var info = MsTlsInfo(version: 0, cipher_suite: 0, alpn: "", certs: [], verified: 0)
	if not ms_tls_info(handle.raw, info) { return null }

	version := info.version
	cipher_suite := info.cipher_suite
	verified := info.verified != 0
	return TlsInfo(
		version: version, cipher_suite: cipher_suite,
		alpn: if info.alpn.is_empty() { null } else { info.alpn.clone() },
		peer_certificates: info.certs.clone(), verified: verified
	)
}

export fn tls_start(
	handle &NativeHandle, options &TlsOptions, timeout &Duration?
) NativeHandle! {
	if not usable_name(options.server_name) { return error(invalid_input()) }

	guard := TlsCtxGuard(ctx: tls_build_ctx(false, options))
	ctx := guard.ctx
	if ctx == null { return error(invalid_input()) }

	return ok(NativeHandle(
		raw: msstd_net_tls_upgrade(
			handle.raw, ctx, options.server_name, true, timeout
		)?
	))
}

export fn tls_accept(
	handle &NativeHandle, options &TlsOptions, timeout &Duration?
) NativeHandle! {
	guard := TlsCtxGuard(ctx: tls_build_ctx(true, options))
	ctx := guard.ctx
	if ctx == null { return error(invalid_input()) }

	return ok(
		NativeHandle(
			raw: msstd_net_tls_upgrade(handle.raw, ctx, "", true, timeout)?
		)
	)
}

export fn tls_connect(
	net &NativeNetwork, address &String, options &TlsOptions, timeout &Duration?
) NativeHandle! {
	if not usable_name(options.server_name) { return error(invalid_input()) }

	guard := TlsCtxGuard(ctx: tls_build_ctx(false, options))
	ctx := guard.ctx
	if ctx == null { return error(invalid_input()) }

	started := monotonic_ns()
	var conn_guard = TlsConnGuard(
		conn: net_connect(net, address, timeout)?, close_on_drop: true
	)
	var rem_timeout Duration? = null

	if timeout != null {
		limit := timeout.nanos
		if limit >= 0 {
			rem_timeout = nanoseconds(
				clamp_int(nanos_left(started, limit.to_uint64() or 0))
			)
		}
	}

	upgraded := NativeHandle(
		raw: msstd_net_tls_upgrade(
			conn_guard.conn.raw, ctx, options.server_name, false, rem_timeout
		)?
	)
	conn_guard.close_on_drop = false
	return ok(upgraded)
}

export fn tls_listen(
	net &NativeNetwork, address &String, options &TlsOptions
) NativeHandle! {
	var guard = TlsCtxGuard(ctx: tls_build_ctx(true, options))
	if guard.ctx == null { return error(invalid_input()) }

	listener := net_listen(net, address)?
	ms_net_listener_set_tls(listener.raw, guard.take())
	return ok(listener)
}
