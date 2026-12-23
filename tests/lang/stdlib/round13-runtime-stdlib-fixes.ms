// conform: tags=testing,tier-io
// conform: phase=test
// ms: allow_effect std.process.run
import (
	Placement, PromiseOptions, cancel_switch,
	promise from "@std/concurrency/promise.ms",
	RetryPolicy, rate_limiter, retry from "@std/concurrency/resilience.ms",
	Closeable, panic from "@std/core.ms",
	Pipe, WriteStream, pipe from "@std/io/io.ms",
	HttpClientOptions, HttpMethod from "@std/net/http.ms",
	Listener, http_client, listen from "@std/net/net.ms",
	RunOptions, run from "@std/os/process.ms",
	Os, os from "@std/os/system.ms",
	expect_equal, expect_error, expect_ok, expect_true from "@std/test/test.ms",
	compile from "@std/text/template.ms",
	milliseconds, monotonic, seconds, sleep from "@std/time.ms",

	recv from "./support/conn.ms",
)

// --- 1. Promise result destructor that parks during MAIL_ENDED / MAIL_DROP ---
type ParkResult {
	id Int
	open Bool
	closed WriteStream[Int]
}

fn move ParkResult.close() Void! {
	if self.open {
		self.open = false
		void sleep(milliseconds(2)).wait()
		void self.closed.write(self.id)
	}
}

fn drain_pipe(p &Pipe[Int]) List[Int]! {
	var out List[Int] = []

	while true {
		v := p.receive()?
		if v == null { break }

		out.append(v)
	}

	return ok(out)
}

fn produce_park_result(id Int, closed, started &Pipe[Int], wait_ms Int) ParkResult! {
	res := ParkResult(id: id, open: true, closed: closed.writer())
	var s = started.writer()
	void s.write(1)
	if wait_ms > 0 { void sleep(milliseconds(wait_ms)).wait() }
	return ok(res)
}

test "promise discarding a parking Closeable result on cancel or foreign drop does not park in mail drain" {
	closed := pipe[Int](16)

	for i in 0..4 {
		sw := cancel_switch()
		started := pipe[Int](2)
		idx := i
		p := promise(
			() => produce_park_result(idx, closed, started, 10),
			options: PromiseOptions(placement: Placement.Spread, cancel: sw.signal())
		)
		void started.receive()
		sw.cancel()
		void p.wait()
	}

	for i in 4..8 {
		started := pipe[Int](2)
		idx := i
		p := promise(
			() => produce_park_result(idx, closed, started, 0),
			options: PromiseOptions(placement: Placement.Spread)
		)
		void started.receive()
		void sleep(milliseconds(10)).wait()
		void p
	}

	void sleep(milliseconds(30)).wait()

	events := expect_ok(drain_pipe(closed))?
	expect_equal(events.length(), 8)?
}

// --- 2. Shape text formatting stops on unwind and does not leak ---
type BoomText {
	id Int
	calls WriteStream[Int]
}

fn BoomText.to_string() String {
	void self.calls.write(self.id)
	if self.id == 1 { panic("boom-to-string") }
	return f"ok-{self.id}"
}

type BoomPair {
	a, b BoomText
}

fn format_list_boom(calls &Pipe[Int]) String! {
	xs := [
		BoomText(id: 1, calls: calls.writer()), BoomText(id: 2, calls: calls.writer())
	]
	return ok(f"{xs}")
}

fn format_record_boom(calls &Pipe[Int]) String! {
	pair := BoomPair(
		a: BoomText(id: 1, calls: calls.writer()),
		b: BoomText(id: 2, calls: calls.writer())
	)
	return ok(f"{pair}")
}

test "shape text formatting stops invoking subsequent to_string hooks on unwind and leaks nothing" {
	c1 := pipe[Int](8)
	_ := expect_error(promise(() => format_list_boom(c1)).wait())?
	expect_equal(expect_ok(drain_pipe(c1))?, [1])?

	c2 := pipe[Int](8)
	_ := expect_error(promise(() => format_record_boom(c2)).wait())?
	expect_equal(expect_ok(drain_pipe(c2))?, [1])?
}

// --- 3. resilience.ms retry() and RateLimiter.acquire() respect cancellation ---
test "retry stops immediately when cancelled during backoff sleep" {
	attempts := pipe[Int](32)
	sw := cancel_switch()

	p := promise(
		() => {
			var w = attempts.writer()
			policy := RetryPolicy(attempts: 20, delay: seconds(5), jitter: false)

			return retry[Int](
				policy,
				n => {
					void w.write(n)
					return error(Error("transient"))
				}
			)
		},
		options: PromiseOptions(placement: Placement.Here, cancel: sw.signal()),
	)

	void sleep(milliseconds(20)).wait()
	sw.cancel()

	err := expect_error(p.wait())?
	expect_equal(err.kind, "ECANCELED")?
	expect_equal(expect_ok(drain_pipe(attempts))?, [1])?
}

test "RateLimiter.acquire exits promptly when cancelled instead of busy-spinning" {
	sw := cancel_switch()
	start := monotonic()

	p := promise(
		() => {
			var limiter = rate_limiter(1, burst: 1)?
			expect_true(limiter.try_acquire())?
			limiter.acquire()
			return ok(0)
		},
		options: PromiseOptions(placement: Placement.Here, cancel: sw.signal()),
	)

	void sleep(milliseconds(25)).wait()
	sw.cancel()
	void p.wait()

	elapsed := monotonic().difference(start)
	expect_true(elapsed.nanos < milliseconds(700).nanos)?
}

// --- 4. http_curl max_header_bytes enforced on HTTP/ status lines and 1xx blocks ---
fn serve_raw_once(var listener &Listener, payload &String) Void! {
	var conn = listener.accept(5.seconds()).wait()?
	void recv(conn, 2.seconds())?
	void conn.output.write(payload.to_bytes())
	void conn.output.flush()
	return conn.close()
}

fn request_raw(payload &String, limit UInt) Void! {
	var listener = listen("127.0.0.1:0")?
	url := f"http://{listener.address()}/"
	srv := promise(
		() => serve_raw_once(listener, payload.clone()),
		options: PromiseOptions(placement: Placement.Here)
	)
	client := http_client(HttpClientOptions(max_header_bytes: limit))?
	res := client.request(method: HttpMethod.Get, url: url)
	void srv.wait()
	void res?
	return ok()
}

test "http client enforces max_header_bytes on oversized status lines and repeated 1xx blocks" {
	big_status := "HTTP/1.1 200 " + "A".repeat(2048) + "\r\nContent-Length: 0\r\n\r\n"
	_ := expect_error(request_raw(big_status, 256))?

	many_1xx := "HTTP/1.1 100 Continue\r\nX-Pad: " + "B".repeat(128) + "\r\n\r\n"
	flood := many_1xx.repeat(8) + "HTTP/1.1 200 OK\r\nContent-Length: 0\r\n\r\n"
	_ := expect_error(request_raw(flood, 512))?
}

// --- 5. proc.c output_limit closes pipes immediately without 1000ms DELAY_MS stall ---
test "process.run returns promptly on max_output_bytes overflow" {
	prog := if os() == Os.Windows { "cmd" } else { "sh" }
	argv := if os() == Os.Windows {
		["/c", "for /L %i in (1,1,50) do @echo 01234567890123456789"]
	} else {
		["-c", "printf '%0512d' 0"]
	}
	start := monotonic()
	_ := expect_error(
		run(
			prog, argv, RunOptions(max_output_bytes: 8, timeout: 5.seconds())
		).wait()
	)?

	elapsed := monotonic().difference(start)
	expect_true(elapsed.nanos < milliseconds(800).nanos)?
}

// --- 6. template/parse.ms caps expression recursion depth ---
test "template parser rejects deeply nested expressions with EBADMSG instead of overflowing stack" {
	parens := "{{ " + "(".repeat(200) + "true" + ")".repeat(200) + " }}"
	e1 := expect_error(compile(parens))?
	expect_equal(e1.kind, "EBADMSG")?

	nots := "{{ " + "not ".repeat(200) + "true }}"
	e2 := expect_error(compile(nots))?
	expect_equal(e2.kind, "EBADMSG")?

	calls := "{{ " + "x | default(".repeat(100) + "1" + ")".repeat(100) + " }}"
	e3 := expect_error(compile(calls))?
	expect_equal(e3.kind, "EBADMSG")?
}
// expect-exit: 0
// expect-tests: passed=7 failed=0
