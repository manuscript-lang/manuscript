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

// The options `http.serve` hands to the server. Absent limits are unlimited, except the
// header limit, which has a default.
export type ServeConfig {
	max_requests, max_body_bytes, max_response_bytes, max_header_bytes Int?
	timeout, grace Duration?
	tls TlsOptions?
}

fn below(v Int?, floor Int) Bool {
	return v != null and v < floor
}

// The nanoseconds of an optional duration: -1 when absent, -2 when below `floor`.
fn duration_ns(d Duration?, floor Int) Int {
	if d == null { return -1 }

	ns := d.to_nanoseconds()
	if ns < floor { return -2 }

	return ns
}

fn check_config(config ServeConfig) Void! {
	limits_bad := (
		below(config.max_requests, 1) or below(config.max_body_bytes, 0)
		or below(config.max_response_bytes, 0) or below(config.max_header_bytes, 1)
	)
	if limits_bad { return error(invalid_input()) }
	if duration_ns(config.timeout, 1) == -2 or duration_ns(config.grace, 0) == -2 {
		return error(invalid_input())
	}
}

// The TLS context of the options (offering HTTP/1.1 unless the options say otherwise),
// or an empty guard without TLS.
fn build_tls(tls TlsOptions?) TlsCtxGuard! {
	if tls == null { return ok(TlsCtxGuard(ctx: null)) }

	var opts = tls.clone()
	if opts.alpn.is_empty() { opts.alpn = ["http/1.1"] }

	ctx := tls_build_ctx(true, opts)
	if ctx == null { return error(invalid_input()) }

	return ok(TlsCtxGuard(ctx: ctx))
}

export fn http_serving_new(
	address String,
	config ServeConfig,
	move handler fn(Int) Int
) NativeServing! {
	check_config(config)?

	tls_guard := build_tls(config.tls)?
	listener := net_listen_plain(address)?
	return msstd_serve_rt_new(
		listener, config.max_requests or -1, config.max_body_bytes or -1,
		config.max_response_bytes or -1,
		config.max_header_bytes or DEFAULT_HEADER_BYTES, duration_ns(config.timeout, 1),
		duration_ns(config.grace, 0), tls_guard.ctx or ms_serve_int_to_ptr(0), handler,
		c_fn(serve_conn_entry_cb), c_fn(h2_drop_cb)
	)
}
