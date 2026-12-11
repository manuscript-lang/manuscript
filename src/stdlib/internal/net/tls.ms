// ms: allow_effect ffi

import (
	Bytes, BytesBuilder from "@std/bytes.ms",
	Ptr from "@std/c.ms",
	TlsInfo, TlsOptions from "@std/net/tls.ms",
	Duration, nanoseconds from "@std/time.ms",

	MsTlsInfo, TlsCtx from "@std/internal/abi.ms",
	NativeHandle,
	NativeNetwork,
	msstd_net_handle_close,
	msstd_net_tls_upgrade from "@std/internal/net/net.ms",
	net_connect, net_listen from "@std/internal/net/rt.ms",
	invalid_input from "@std/internal/runtime/errors.ms",
	clamp_int, monotonic_ns, nanos_left from "@std/internal/time/clock.ms",
)

extern fn ms_tls_ctx_build(
	server Bool, certificate_pem, private_key_pem, roots_pem String,
	require_client_certificate Bool, alpn Bytes
) Ptr[TlsCtx]?

extern fn ms_tls_info(conn NativeHandle, var info &MsTlsInfo) Bool

extern fn ms_net_tls_ctx_release(ctx Ptr[TlsCtx]?) Void

extern fn ms_net_listener_set_tls(listener NativeHandle, ctx Ptr[TlsCtx]?) Void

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
		msstd_net_handle_close(self.conn)
	}
}

fn encode_alpn(names &List[String]) Bytes? {
	var total UInt = 0
	var out = BytesBuilder()

	for name in names {
		raw := name.view_bytes()
		n := raw.length()
		if n == 0 or n > 255 or total > 65535 - 1 - n { return null }

		out.append(n.to_uint8() or 0)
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

export fn tls_info_of(handle &NativeHandle) TlsInfo! {
	var info = MsTlsInfo(version: 0, cipher_suite: 0, alpn: "", certs: [], verified: 0)
	if not ms_tls_info(handle, info) { return error(invalid_input()) }

	version := info.version
	cipher_suite := info.cipher_suite
	verified := info.verified != 0
	return ok(TlsInfo(
		version: version, cipher_suite: cipher_suite, alpn: info.alpn.clone(),
		peer_certificates: info.certs.clone(), verified: verified
	))
}

export fn tls_start(
	handle &NativeHandle, options &TlsOptions, timeout &Duration?
) NativeHandle! {
	if not usable_name(options.server_name) { return error(invalid_input()) }

	guard := TlsCtxGuard(ctx: tls_build_ctx(false, options))
	ctx := guard.ctx
	if ctx == null { return error(invalid_input()) }

	return msstd_net_tls_upgrade(handle, ctx, options.server_name, true, timeout)
}

export fn tls_accept(
	handle &NativeHandle, options &TlsOptions, timeout &Duration?
) NativeHandle! {
	guard := TlsCtxGuard(ctx: tls_build_ctx(true, options))
	ctx := guard.ctx
	if ctx == null { return error(invalid_input()) }

	return msstd_net_tls_upgrade(handle, ctx, "", true, timeout)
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
		limit := timeout.to_nanoseconds()
		if limit >= 0 {
			rem_timeout = nanoseconds(
				clamp_int(nanos_left(started, limit.to_uint64() or 0))
			)
		}
	}

	upgraded := msstd_net_tls_upgrade(
		conn_guard.conn, ctx, options.server_name, false, rem_timeout
	)?
	conn_guard.close_on_drop = false
	return ok(upgraded)
}

export fn tls_listen(
	net &NativeNetwork, address &String, options &TlsOptions
) NativeHandle! {
	var guard = TlsCtxGuard(ctx: tls_build_ctx(true, options))
	if guard.ctx == null { return error(invalid_input()) }

	listener := net_listen(net, address)?
	ms_net_listener_set_tls(listener, guard.take())
	return ok(listener)
}
