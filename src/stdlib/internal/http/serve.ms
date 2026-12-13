// ms: allow_effect ffi
// ms: allow_effect std.clock.sleep

import (
	Ptr, c_fn from "@std/c.ms",
	Placement, Promise, PromiseOptions, promise from "@std/concurrency/promise.ms",
	Pipe, WriteStream, pipe from "@std/io/io.ms",
	HttpExchange, HttpServer, HttpServerOptions, native_handler from "@std/net/http.ms",
	TlsOptions from "@std/net/tls.ms",
	Duration, nanoseconds, sleep from "@std/time.ms",

	* as net_abi from "@std/internal/abi/net.ms",
	ms_serve_rt_conn_get, ms_serve_rt_conn_handshake,
	msstd_serve_rt_new from "@std/internal/abi/net.ms",
	MS_STATUS_OK from "@std/internal/abi/status.ms",
	serve_h1_conn from "@std/internal/http/serve_h1.ms",
	serve_h2_conn from "@std/internal/http/serve_h2.ms",
	CONN_HAS_TLS, CONN_IS_H2, CONN_IS_RESUMED, CONN_TIMEOUT_NS, NativeAccepted,
	NativeServing, NativeWorker, NativeWorkerSpec, ServeConn,
	serve_rt_address from "@std/internal/http/serve_types.ms",
	TlsCtxGuard, tls_build_ctx from "@std/internal/net/net.ms",
	net_listen_plain from "@std/internal/net/rt.ms",
	NO_POS, invalid_input from "@std/internal/runtime/errors.ms",
)

DEFAULT_HEADER_BYTES UInt := 1048576

export fn serve_conn_entry_cb(rt_conn Ptr[ServeConn]) Void {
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

export fn http_serving_new(
	address &String,
	config &HttpServerOptions,
	move handler fn(Int) Int
) NativeServing! {
	check_config(config)?

	tls_guard := build_tls(config.tls)?
	listener := net_listen_plain(address)?
	return ok(NativeServing(
		raw: msstd_serve_rt_new(
			listener.raw, config.max_requests or NO_POS,
			config.max_body_bytes or NO_POS, config.max_response_bytes or NO_POS,
			config.max_header_bytes or DEFAULT_HEADER_BYTES,
			duration_ns(config.timeout), duration_ns(config.grace), tls_guard.ctx,
			handler, c_fn(serve_conn_entry_cb)
		)?
	))
}

// The serving, which the accept loop owns and releases (and so closes the listener)
// when it ends. Workers get a share of what they use, so the listener never leaves its
// thread.
type ServingHandle {
	serving NativeServing
}

fn move ServingHandle.close() Void! {
	net_abi.msstd_serve_rt_release(self.serving.raw)
}

// One worker's HTTP engine, which owns its connections as poller registrations rather
// than as tasks. Closing it drains them.
type WorkerHandle {
	worker NativeWorker
}

fn move WorkerHandle.close() Void! {
	net_abi.msstd_serve_rt_worker_close(self.worker.raw)
}

// The accept loop's pipes and workers. Its close, which runs when the loop returns, is
// cancelled or faults, ends the pipes so the workers drain side by side, then joins
// them.
type Accepting {
	deals List[WriteStream[NativeAccepted]]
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
		queue := pipe[NativeAccepted](1024)
		accepting.deals.append(queue.writer())

		spec := NativeWorkerSpec(
			raw: net_abi.msstd_serve_rt_spec(listening.serving.raw)
		)
		accepting.workers.append(start_worker(spec, queue))
		i += 1
	}

	var next = 0

	// The back-off, in nanoseconds, between accept attempts that failed for a reason no
	// retry fixes (EMFILE, ENFILE, ENOBUFS, ENOMEM): 5 ms, doubling up to 1 s.
	var pause = 5000000

	while true {
		accepted := net_abi.msstd_serve_rt_accept(listening.serving.raw)

		if accepted.is_error() {
			if accepted.err().kind == "EBADF" { return ok() }

			// The runtime already retried the errors of a single connection. What is
			// left (out of descriptors or memory) waits for something to close, longer
			// each time.
			void sleep(nanoseconds(pause)).wait()
			pause = if pause < 500000000 { pause * 2 } else { 1000000000 }
			continue
		}

		pause = 5000000
		void accepting.deals[next].write(NativeAccepted(raw: accepted.get()))
		next = (next + 1) % count
	}
}

// Starts one worker on the least loaded thread. A returned promise owns what it
// captures, so the share of the serving and the pipe belong to the worker for as long
// as it runs.
fn start_worker(spec NativeWorkerSpec, input Pipe[NativeAccepted]) Promise[Void] {
	return promise(
		() => serve_worker(spec, input),
		options: PromiseOptions(placement: Placement.Spread)
	)
}

// Runs one worker on the thread the runtime placed this promise on: it adopts each
// connection it is dealt, and the poller drives them from there.
fn serve_worker(spec &NativeWorkerSpec, input &Pipe[NativeAccepted]) Void! {
	engine := WorkerHandle(
		worker: NativeWorker(raw: net_abi.msstd_serve_rt_worker_new(spec.raw)?)
	)

	while true {
		item := input.receive()
		if item.is_error() { break }

		raw := item.get()

		if raw != null {
			var taken = raw
			fd := taken.raw
			taken.raw = 0
			net_abi.msstd_serve_rt_worker_adopt(engine.worker.raw, fd)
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
	serving := http_serving_new(address, options, native_handler(handler))?
	bound := serve_rt_address(serving)
	listening := ServingHandle(serving: serving)
	workers := net_abi.msrt_runtime_limit()
	accepting := promise(() => accept_loop(listening, workers))
	return ok(HttpServer(accepting: accepting, bound: bound, stopped: false))
}
