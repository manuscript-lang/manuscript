// ms: allow_effect ffi

import (
	Bytes, BytesBuilder from "@std/bytes.ms",
	Ptr from "@std/c.ms",
	TlsInfo, TlsOptions from "@std/net/tls.ms",
	Duration, nanoseconds from "@std/time.ms",

	ms_net_handle_free, ms_net_listener_set_tls, ms_net_read, ms_net_tls_ctx_release,
	ms_tls_ctx_build, ms_tls_info, msstd_net_bind, msstd_net_datagram_send_ip,
	msstd_net_dial, msstd_net_handle_close, msstd_net_lookup_sys,
	msstd_net_tls_upgrade from "@std/internal/abi/net.ms",
	NetHandle, TlsCtx from "@std/internal/abi/types.ms",
	HostPort, ip_parse, ip_text, parse_port,
	split_host_port from "@std/internal/net/ip.ms",
	invalid_input from "@std/internal/runtime/errors.ms",
	clamp_int, monotonic_ns, nanos_left from "@std/internal/time/clock.ms",
)

READ_CHUNK UInt := 65536

// RAII drop owner for a `NetHandle` stored inside a multi-field struct or closure.
export opaque type NetSocket {
	raw Ptr[NetHandle]?
}

fn move NetSocket.drop() Void {
	ms_net_handle_free(self.raw)
}

export fn net_socket(raw Ptr[NetHandle]?) NetSocket {
	return NetSocket(raw: raw)
}

export fn net_socket_raw(sock &NetSocket) Ptr[NetHandle]? {
	return sock.raw
}

// The next chunk of at most `max_bytes` (64 KiB when not given), or null at the end of
// the stream.
// ms: allow_effect ffi
export fn net_connection_read(
	raw Ptr[NetHandle]?, max_bytes UInt?, timeout Duration?
) Bytes?! {
	cap := max_bytes or READ_CHUNK
	return ms_net_read(raw, timeout, if cap < READ_CHUNK { cap } else { READ_CHUNK })
}

export fn net_datagram_send(
	raw Ptr[NetHandle]?, data &Bytes, address &String, timeout &Duration?
) Void! {
	hp := split_host_port(address)
	if hp == null or hp.host.is_empty() { return error(invalid_input()) }

	ip := ip_parse(hp.host.view_bytes())
	port := parse_port(hp.port)
	if ip == null or port == null { return error(invalid_input()) }

	return msstd_net_datagram_send_ip(raw, data, ip_text(ip), port, ip.v6, timeout)
}

export fn net_connect(address &String, timeout &Duration?) Ptr[NetHandle]?! {
	hp := split_host_port(address)
	if hp == null or hp.host.is_empty() or hp.host.view_bytes().index_of_byte(
		0
	) != null {
		return error(invalid_input())
	}

	port := parse_port(hp.port)
	if port == null { return error(invalid_input()) }

	return msstd_net_dial(hp.host, port, timeout)
}

export fn net_connect_unix(path &String, timeout &Duration?) Ptr[NetHandle]?! {
	return msstd_net_dial(path, -1, timeout)
}

type BindSpec {
	ip String
	port Int
	v6, any_host Bool
}

// The bind target: an empty host listens on every address.
fn bind_target(hp &HostPort, port Int?) BindSpec! {
	if port == null { return error(invalid_input()) }
	if hp.host.is_empty() {
		return ok(BindSpec(ip: "::", port: port, v6: true, any_host: true))
	}

	ip := ip_parse(hp.host.view_bytes())
	if ip == null { return error(invalid_input()) }

	return ok(BindSpec(ip: ip_text(ip), port: port, v6: ip.v6, any_host: false))
}

fn parse_bind_target(address &String) BindSpec! {
	hp := split_host_port(address)
	if hp == null { return error(invalid_input()) }

	port := parse_port(hp.port)
	return bind_target(hp, port)
}

fn bind_flags(v6, any_host, datagram Bool) UInt8 {
	val := (
		(if v6 { 1 } else { 0 }) + (if any_host { 2 } else { 0 })
		+ (if datagram { 4 } else { 0 })
	)
	return val.to_uint8_wrapping()
}

export fn net_listen(address &String) Ptr[NetHandle]?! {
	spec := parse_bind_target(address)?
	return msstd_net_bind(spec.ip, spec.port, bind_flags(spec.v6, spec.any_host, false))
}

export fn net_bind_datagram(address &String) Ptr[NetHandle]?! {
	spec := parse_bind_target(address)?
	return msstd_net_bind(spec.ip, spec.port, bind_flags(spec.v6, spec.any_host, true))
}

export fn net_listen_unix(path &String) Ptr[NetHandle]?! {
	return msstd_net_bind(path, -1, 0)
}

export fn net_lookup_family(
	name &String, family Int, max_records UInt?, timeout &Duration?
) List[String]! {
	if name.is_empty() or name.view_bytes().index_of_byte(0) != null {
		return error(invalid_input())
	}
	return msstd_net_lookup_sys(name, family, max_records, timeout)
}

// Whether `address` is an IP literal with a port, the form of a DNS server address.
export fn dns_server_valid(address &String) Bool {
	hp := split_host_port(address)
	if hp == null { return false }

	return ip_parse(hp.host.view_bytes()) != null and parse_port(hp.port) != null
}

fn usable_name(name &String) Bool {
	raw := name.view_bytes()
	return not raw.is_empty() and raw.index_of_byte(0) == null
}

export type TlsCtxGuard {
	ctx Ptr[TlsCtx]?
}

fn move TlsCtxGuard.drop() Void {
	if self.ctx != null { ms_net_tls_ctx_release(self.ctx) }
}

fn var TlsCtxGuard.take() Ptr[TlsCtx]? {
	ctx := self.ctx
	self.ctx = null
	return ctx
}

type TlsConnGuard {
	close_on_drop Bool
	raw Ptr[NetHandle]?
}

fn move TlsConnGuard.drop() Void {
	if self.close_on_drop { msstd_net_handle_close(self.raw) }
	ms_net_handle_free(self.raw)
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

// The TLS details of `raw`; null for a plain connection.
export fn tls_info_of(raw Ptr[NetHandle]?) TlsInfo? {
	info := ms_tls_info(raw)
	if info == null { return null }

	return TlsInfo(
		version: info.version, cipher_suite: info.cipher_suite,
		alpn: if info.alpn.is_empty() { null } else { info.alpn.clone() },
		peer_certificates: info.certs.clone(), verified: info.verified != 0
	)
}

export fn tls_start(
	raw Ptr[NetHandle]?, options &TlsOptions, timeout &Duration?
) Ptr[NetHandle]?! {
	if not usable_name(options.server_name) { return error(invalid_input()) }

	guard := TlsCtxGuard(ctx: tls_build_ctx(false, options))
	ctx := guard.ctx
	if ctx == null { return error(invalid_input()) }

	return msstd_net_tls_upgrade(raw, ctx, options.server_name, true, timeout)
}

export fn tls_accept(
	raw Ptr[NetHandle]?, options &TlsOptions, timeout &Duration?
) Ptr[NetHandle]?! {
	guard := TlsCtxGuard(ctx: tls_build_ctx(true, options))
	ctx := guard.ctx
	if ctx == null { return error(invalid_input()) }

	return msstd_net_tls_upgrade(raw, ctx, "", true, timeout)
}

export fn tls_connect(
	address &String, options &TlsOptions, timeout &Duration?
) Ptr[NetHandle]?! {
	if not usable_name(options.server_name) { return error(invalid_input()) }

	guard := TlsCtxGuard(ctx: tls_build_ctx(false, options))
	ctx := guard.ctx
	if ctx == null { return error(invalid_input()) }

	started := monotonic_ns()
	var conn_guard = TlsConnGuard(
		raw: net_connect(address, timeout)?, close_on_drop: true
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

	upgraded := msstd_net_tls_upgrade(
		conn_guard.raw, ctx, options.server_name, false, rem_timeout
	)?
	conn_guard.close_on_drop = false
	return ok(upgraded)
}

export fn tls_listen(address &String, options &TlsOptions) Ptr[NetHandle]?! {
	var guard = TlsCtxGuard(ctx: tls_build_ctx(true, options))
	if guard.ctx == null { return error(invalid_input()) }

	listener := net_listen(address)?
	ms_net_listener_set_tls(listener, guard.take())
	return ok(listener)
}
