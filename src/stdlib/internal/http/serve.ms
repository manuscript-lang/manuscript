// ms: allow_effect ffi

import (
	BytesBuilder from "@std/bytes.ms",
	Ptr, bytes_ptr, c_fn from "@std/c.ms",
	Placement, Promise, PromiseOptions, adopt,
	promise from "@std/concurrency/promise.ms",
	Pipe, WriteStream, pipe from "@std/io/io.ms",
	HttpExchange, HttpHeaders, HttpServer, HttpServerOptions, headers,
	native_handler from "@std/net/http.ms",
	TlsOptions from "@std/net/tls.ms",
	Duration from "@std/time.ms",

	count_of from "@std/internal/abi/c.ms",
	* as net_abi from "@std/internal/abi/net.ms",
	ms_serve_int_to_ptr, ms_serve_rt_conn_consume, ms_serve_rt_conn_end,
	ms_serve_rt_conn_fill, ms_serve_rt_conn_get, ms_serve_rt_conn_handshake,
	ms_serve_rt_conn_idle, ms_serve_rt_conn_set, ms_serve_rt_conn_slot,
	ms_serve_rt_conn_write_ptr, msstd_serve_rt_new from "@std/internal/abi/net.ms",
	ms_token_free, ms_token_post, msrt_promise_sleep,
	msrt_runtime_limit from "@std/internal/abi/runtime.ms",
	MS_STATUS_CANCELLED, MS_STATUS_CLOSED, MS_STATUS_OK,
	MS_STATUS_TIMED_OUT from "@std/internal/abi/status.ms",
	H2Session, HttpServing, HttpWorker, HttpWorkerSpec,
	ServeConn from "@std/internal/abi/types.ms",
	H1BodyDecoder, H1_BODY_NONE, h1_body_new from "@std/internal/http/h1_body.ms",
	h1_format_date from "@std/internal/http/h1_parse.ms",
	serve_h1_conn from "@std/internal/http/serve_h1.ms",
	serve_h2_conn from "@std/internal/http/serve_h2.ms",
	TlsCtxGuard, net_listen, net_socket, net_socket_raw,
	tls_build_ctx from "@std/internal/net/net.ms",
	buf_slot_ref from "@std/internal/runtime/buf.ms",
	NO_POS, invalid_input, resource_closed,
	timed_out from "@std/internal/runtime/errors.ms",
	clamp_int, monotonic_ns, wall_clock_seconds from "@std/internal/time/clock.ms",
)

export DRAIN_LIMIT UInt := 262144
export CONN_MAX_BODY := 1
CONN_MAX_RESPONSE := 2
export CONN_MAX_HEADER := 3
export CONN_TIMEOUT_NS := 4
CONN_HAS_TLS := 6
CONN_IS_H2 := 7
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

export fn ex_slot_from_addr(addr Int) Ptr[ServeEx] {
	return ms_serve_int_to_ptr(addr)
}

export fn ex_view(addr Int) &ServeEx {
	return buf_slot_ref[ServeEx](ex_slot_from_addr(addr))
}

export fn serve_addr_to_int(a UInt64) Int {
	return a.to_int_wrapping()
}

export fn wait_conn_input(
	rt_conn Ptr[ServeConn], idle Bool, deadline Int, var taken &Bool
) Int {
	if idle {
		ms_serve_rt_conn_set(rt_conn, CONN_SET_IDLE, 1)
		void ms_serve_rt_conn_idle(rt_conn, true)
	}

	fst := ms_serve_rt_conn_fill(rt_conn, deadline).to_int()

	if idle and ms_serve_rt_conn_idle(rt_conn, false) {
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
		if ms_serve_rt_conn_fill(c, dl) != 0 { break }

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
	now := wall_clock_seconds()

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
	if not ms_serve_rt_conn_slot(rt_conn, true) { return "server busy" }

	return ""
}

DEFAULT_HEADER_BYTES UInt := 1048576

fn serve_conn_entry_cb(rt_conn Ptr[ServeConn]) Void {
	if ms_serve_rt_conn_handshake(rt_conn).to_int() != MS_STATUS_OK { return }

	if ms_serve_rt_conn_get(rt_conn, CONN_IS_H2) != 0 {
		serve_h2_conn(rt_conn)
		return
	}

	serve_h1_conn(rt_conn)
}

fn is_zero(v UInt?) Bool {
	return v != null and v == 0
}

// Whether a duration is set and shorter than `floor` nanoseconds.
fn below(d &Duration?, floor Int) Bool {
	return d != null and d.nanos < floor
}

// The nanoseconds the runtime takes for an optional duration: -1 when absent.
fn duration_ns(d &Duration?) Int {
	if d == null { return -1 }
	return d.nanos
}

fn check_config(config &HttpServerOptions) Void! {
	if is_zero(config.max_requests) or is_zero(config.max_header_bytes) {
		return error(invalid_input())
	}
	if below(config.timeout, 1) or below(config.grace, 0) {
		return error(invalid_input())
	}
}

// The TLS context of the options (offering HTTP/1.1 unless the options say otherwise),
// or an empty guard without TLS.
fn build_tls(tls &TlsOptions?) TlsCtxGuard! {
	if tls == null { return ok(TlsCtxGuard(ctx: null)) }

	var opts = tls.clone()
	if opts.alpn.is_empty() { opts.alpn = ["http/1.1"] }

	ctx := tls_build_ctx(true, opts)
	if ctx == null { return error(invalid_input()) }

	return ok(TlsCtxGuard(ctx: ctx))
}

// The serving, which the accept loop owns and releases (and so closes the listener)
// when it ends. Workers get a share of what they use, so the listener never leaves its
// thread.
type ServingHandle {
	raw Ptr[HttpServing]?
}

fn move ServingHandle.close() Void! {
	net_abi.ms_serve_rt_serving_free(self.raw)
}

fn http_serving_new(
	address &String,
	config &HttpServerOptions,
	move handler fn(Int) Int
) ServingHandle! {
	check_config(config)?

	tls_guard := build_tls(config.tls)?
	listener := net_socket(net_listen(address)?)
	return ok(ServingHandle(
		raw: msstd_serve_rt_new(
			net_socket_raw(listener), config.max_requests or NO_POS,
			config.max_body_bytes or NO_POS, config.max_response_bytes or NO_POS,
			config.max_header_bytes or DEFAULT_HEADER_BYTES,
			duration_ns(config.timeout), duration_ns(config.grace), tls_guard.ctx,
			handler, c_fn(serve_conn_entry_cb)
		)?
	))
}

type WorkerSpec {
	raw Ptr[HttpWorkerSpec]?
}

fn move WorkerSpec.drop() Void {
	net_abi.ms_serve_rt_spec_free(self.raw)
}

fn WorkerSpec.clone() WorkerSpec {
	return WorkerSpec(raw: net_abi.ms_serve_rt_spec_retain(self.raw))
}

// One worker's HTTP engine, which owns its connections as poller registrations rather
// than as tasks. Closing it drains them.
type WorkerHandle {
	raw Ptr[HttpWorker]?
}

fn move WorkerHandle.close() Void! {
	net_abi.ms_serve_rt_worker_free(self.raw)
}

type Accepted {
	raw Int
}

fn move Accepted.drop() Void {
	if self.raw != 0 { net_abi.msstd_net_pending_release(self.raw) }
}

// The accept loop's pipes and workers. Its close, which runs when the loop returns, is
// cancelled or faults, ends the pipes so the workers drain side by side, then joins
// them.
type Accepting {
	deals List[WriteStream[Accepted]]
	workers List[Promise[Void]]
}

fn move Accepting.close() Void! {
	while not self.deals.is_empty() {
		deal := self.deals.pop()

		if deal != null {
			var closing = deal
			void closing.close()
		}
	}

	for worker in self.workers {
		worker.cancel()
	}
	self.workers = []
}

// Accepts until the listener fails, dealing each connection to the next worker. An
// accept that fails for lack of descriptors or memory pauses briefly instead of ending
// the server.
fn accept_loop(listening &ServingHandle, count Int) Void! {
	var accepting = Accepting(deals: [], workers: [])
	var i = 0

	while i < count {
		queue := pipe[Accepted](1024)
		accepting.deals.append(queue.writer())

		spec := WorkerSpec(raw: net_abi.msstd_serve_rt_spec(listening.raw))
		accepting.workers.append(start_worker(spec, queue))
		i += 1
	}

	var next = 0

	// The back-off, in nanoseconds, between accept attempts that failed for a reason no
	// retry fixes (EMFILE, ENFILE, ENOBUFS, ENOMEM): 5 ms, doubling up to 1 s.
	var pause = 5000000

	while true {
		accepted := net_abi.msstd_serve_rt_accept(listening.raw)

		if accepted.is_error() {
			if accepted.err().kind == "EBADF" { return ok() }

			// The runtime already retried the errors of a single connection. What is
			// left (out of descriptors or memory) waits for something to close, longer
			// each time.
			void adopt[Void](msrt_promise_sleep(pause)).wait()
			pause = if pause < 500000000 { pause * 2 } else { 1000000000 }
			continue
		}

		pause = 5000000
		void accepting.deals[next].write(Accepted(raw: accepted.get()))
		next = (next + 1) % count
	}
}

// Starts one worker on the least loaded thread. A returned promise owns what it
// captures, so the share of the serving and the pipe belong to the worker for as long
// as it runs.
fn start_worker(spec WorkerSpec, input Pipe[Accepted]) Promise[Void] {
	return promise(
		() => serve_worker(spec, input),
		options: PromiseOptions(placement: Placement.Spread)
	)
}

// Runs one worker on the thread the runtime placed this promise on: it adopts each
// connection it is dealt, and the poller drives them from there.
fn serve_worker(spec &WorkerSpec, input &Pipe[Accepted]) Void! {
	engine := WorkerHandle(raw: net_abi.msstd_serve_rt_worker_new(spec.raw))

	while true {
		item := input.receive()
		if item.is_error() { break }

		raw := item.get()

		if raw != null {
			var taken = raw
			fd := taken.raw
			taken.raw = 0
			net_abi.msstd_serve_rt_worker_adopt(engine.raw, fd)
		} else {
			break
		}
	}
}

// Starts an HTTP server on `address`: binds the listener, then runs the accept loop as
// a promise. Each worker owns a share of the options and handler and a pipe of accepted
// connections.
export fn http_serve(
	address &String,
	move handler fn(var &HttpExchange) Void!,
	options &HttpServerOptions
) HttpServer! {
	listening := http_serving_new(address, options, native_handler(handler))?
	bound := net_abi.ms_serve_rt_address_text(listening.raw)
	workers := msrt_runtime_limit()
	accepting := promise(() => accept_loop(listening, workers))
	return ok(HttpServer(accepting: accepting, bound: bound, stopped: false))
}
