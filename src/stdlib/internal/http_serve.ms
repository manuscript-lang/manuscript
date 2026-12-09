// ms: allow_effect ffi

import (
	Ptr, c_fn from "@std/c.ms",
	TlsOptions from "@std/net/tls.ms",
	Duration from "@std/time.ms",

	invalid_input from "@std/internal/errors.ms",
	NativeServing,
	ms_serve_int_to_ptr,
	ms_serve_rt_conn_get,
	ms_serve_rt_conn_handshake,
	msstd_serve_rt_new from "@std/internal/http.ms",
	h2_drop_cb from "@std/internal/http_h2.ms",
	serve_h1_conn from "@std/internal/http_serve_h1.ms",
	serve_h2_conn from "@std/internal/http_serve_h2.ms",
	CONN_HAS_TLS,
	CONN_IS_H2,
	CONN_IS_RESUMED,
	CONN_TIMEOUT_NS,
	MS_STATUS_OK from "@std/internal/http_serve_types.ms",
	net_listen_plain from "@std/internal/net_rt.ms",
	TlsCtxGuard, tls_build_ctx from "@std/internal/net_tls.ms",
)

DEFAULT_HEADER_BYTES := 1048576

export fn serve_conn_entry_cb(rt_conn Ptr[Void]) Void {
	timeout_ns := ms_serve_rt_conn_get(rt_conn, CONN_TIMEOUT_NS)

	if (
		ms_serve_rt_conn_get(rt_conn, CONN_HAS_TLS) != 0
		and ms_serve_rt_conn_get(rt_conn, CONN_IS_RESUMED) == 0
	) {
		hst := ms_serve_rt_conn_handshake(rt_conn, timeout_ns).to_int()
		if hst != MS_STATUS_OK { return }
	}

	if ms_serve_rt_conn_get(rt_conn, CONN_IS_H2) != 0 {
		serve_h2_conn(rt_conn)
		return
	}

	serve_h1_conn(rt_conn)
}

export fn http_serving_new(
	address String,
	max_requests,
	max_body_bytes,
	max_response_bytes,
	max_header_bytes Int?,
	timeout,
	grace Duration?,
	tls TlsOptions?,
	move handler fn(Int) Int
) NativeServing! {
	if max_requests != null and max_requests <= 0 {
		return error(invalid_input())
	}
	if max_body_bytes != null and max_body_bytes < 0 {
		return error(invalid_input())
	}
	if max_response_bytes != null and max_response_bytes < 0 {
		return error(invalid_input())
	}
	if max_header_bytes != null and max_header_bytes <= 0 {
		return error(invalid_input())
	}

	var timeout_ns = -1
	t := timeout

	if t != null {
		ns := t.to_nanoseconds()
		if ns <= 0 { return error(invalid_input()) }

		timeout_ns = ns
	}

	var grace_ns = -1
	g := grace

	if g != null {
		ns := g.to_nanoseconds()
		if ns < 0 { return error(invalid_input()) }

		grace_ns = ns
	}

	mr := max_requests or -1
	mb := max_body_bytes or -1
	mresp := max_response_bytes or -1
	mhdr := max_header_bytes or DEFAULT_HEADER_BYTES
	var tls_guard = TlsCtxGuard(ctx: null)

	if tls != null {
		var opts = tls.clone()
		if opts.alpn.is_empty() { opts.alpn = ["http/1.1"] }

		ctx := tls_build_ctx(true, opts)
		if ctx == null { return error(invalid_input()) }

		tls_guard = TlsCtxGuard(ctx: ctx)
	}

	listener := net_listen_plain(address)?
	return msstd_serve_rt_new(
		listener, mr, mb, mresp, mhdr, timeout_ns, grace_ns,
		tls_guard.ctx or ms_serve_int_to_ptr(0), handler, c_fn(serve_conn_entry_cb),
		c_fn(h2_drop_cb)
	)
}
