// conform: tags=testing,tier-io
// conform: phase=test
import (
	Bytes from "@std/bytes.ms",
	PromiseOptions from "@std/concurrency/promise.ms",
	fetch from "@std/net/fetch.ms",
	HttpExchange, HttpServer, HttpServerOptions from "@std/net/http.ms",
	connect, listen, serve from "@std/net/net.ms",
	memory_usage from "@std/os/system.ms",
	expect_ok from "@std/test/test.ms",
	sleep from "@std/time.ms",

	recv, send from "./support/conn.ms",
)

fn faulting(var exchange HttpExchange) Void! {
	big := "x".repeat(1000000)
	xs List[Int] := []
	n := xs[big.length()]
	if big.length() + n > 5 { return ok() }
}

test "a faulting handler releases the values its frames own" {
	server := expect_ok(serve(address: "127.0.0.1:0", handler: faulting))?
	before := (expect_ok(memory_usage())?).resident

	for i in 0..100 {
		var client = expect_ok(connect(server.address(), timeout: 2.seconds()).wait())?
		send(client, "GET / HTTP/1.1\r\nHost: t\r\nConnection: close\r\n\r\n")?

		reply_bytes := recv(client, 3.seconds())?
		head := (reply_bytes or Bytes([])).decode_utf8() or ""
		if not head.starts_with("HTTP/1.1 500") { return error(Error(head)) }
	}

	// Each leaked fault kept 1 MB, so 100 faults would grow the process by 100 MB; the
	// allocator keeps some freed blocks resident (about 21 MB on Linux arm64), which is
	// not growth.
	grown := (expect_ok(memory_usage())?).resident - before
	if grown > 45000000 { return error(Error(f"resident memory grew {grown} bytes")) }
}

fn hanging(var exchange HttpExchange) Void! {
	sleep(30.seconds()).wait()?
}

// Closing cancels the hanging handlers at once rather than waiting out their sleep.
fn hanging_server() HttpServer! {
	return serve(
		address: "127.0.0.1:0",
		handler: hanging,
		options: HttpServerOptions(grace: 0.seconds()),
	)
}

test "a fetch cancelled by its timeout releases its read buffer" {
	server := hanging_server()?
	url := f"http://{server.address()}/"

	// Warm up the thread's buffers and the connection pool before measuring.
	for i in 0..20 {
		void fetch(url).with(options: PromiseOptions(timeout: 1.milliseconds())).wait()
	}

	before := (expect_ok(memory_usage())?).resident

	for i in 0..300 {
		timed_out := fetch(url).with(
			options: PromiseOptions(timeout: 1.milliseconds())
		).wait()
		if timed_out.is_ok() { return error(Error("a hanging handler answered")) }
	}

	// Each cancelled read leaked a 64 KiB buffer, so 300 fetches grew the process by
	// about 19 MB.
	grown := (expect_ok(memory_usage())?).resident - before
	if grown > 8000000 { return error(Error(f"resident memory grew {grown} bytes")) }
}

test "a fetch cancelled by its timeout frees the request state its frames own" {
	// Warm up the pools and rings: one fetch waits long enough for its request to be
	// sent; the rest cancel at once.
	warm := listen("127.0.0.1:0")?
	warm_url := f"http://{warm.address()}/"
	void fetch(warm_url).with(options: PromiseOptions(timeout: 5.milliseconds())).wait()
	for i in 0..200 {
		void fetch(warm_url).with(
			options: PromiseOptions(timeout: 0.milliseconds())
		).wait()
	}
	warm.close()?

	// The fetches go to a listener that never answers. An HTTP server here would keep a
	// hanging handler for each fetch it accepted before the fetch cancelled, and a
	// loaded runner lets more through, so its heap would count them. Each round closes
	// its listener before measuring, so the heap counts only what the fetches left. A
	// leak grows it in every round; a pool or ring that grows to a new high-water mark
	// moves it by a few kilobytes in one round. So the check fails only when no round
	// came back near where it started.
	var least = 0
	var seen = ""

	for round in 0..3 {
		before := (expect_ok(memory_usage())?).heap_used
		silent := listen("127.0.0.1:0")?
		url := f"http://{silent.address()}/"

		for i in 0..2000 {
			timed_out := fetch(url).with(
				options: PromiseOptions(timeout: 0.milliseconds())
			).wait()
			if timed_out.is_ok() { return error(Error("a silent listener answered")) }
		}

		silent.close()?

		// The method, URLs, header vectors and pool key leaked about 340 bytes per
		// cancelled fetch.
		first := (expect_ok(memory_usage())?).heap_used - before
		grown := settled_growth(before, 2000 * 64)?
		seen = seen + f" {first}->{grown}"
		if round == 0 or grown < least {
			least = grown
		}
	}

	if least > 2000 * 64 {
		return error(Error(
			f"heap grew at least {least} bytes in every round of 2000 cancelled fetches"
				+ f" (each round, at close and after settling:{seen})"
		))
	}
}

// How far the heap stays above `before`. A cancelled fetch's connection and the
// listener's unclaimed connections close on the network thread after the fetch
// returns, so their memory comes back a little later; a leak never does. So this
// looks again for up to a second while the heap is above `limit`, and keeps the
// lowest figure.
fn settled_growth(before, limit Int) Int! {
	var least = (expect_ok(memory_usage())?).heap_used - before
	var looks = 0

	while least > limit and looks < 50 {
		sleep(20.milliseconds()).wait()?
		now := (expect_ok(memory_usage())?).heap_used - before
		if now < least { least = now }
		looks += 1
	}

	return ok(least)
}

test "a fetch cancelled while it waits for the response frees the cancellation error" {
	server := hanging_server()?
	url := f"http://{server.address()}/"

	// The first fetches warm the connection pool and the thread's buffers.
	for i in 0..20 {
		void fetch(url).with(options: PromiseOptions(timeout: 5.milliseconds())).wait()
	}

	// A leak grows the heap in every round; the pool and rings that settle while a
	// loaded runner cancels fetches move it up or down by a few kilobytes in one round.
	// So the check fails only when no round came back near where it started.
	var least = 0

	for round in 0..3 {
		before := (expect_ok(memory_usage())?).heap_used

		for i in 0..150 {
			timed_out := fetch(url).with(
				options: PromiseOptions(timeout: 3.milliseconds())
			).wait()
			if timed_out.is_ok() { return error(Error("a hanging handler answered")) }
		}

		// The error a cancelled read returns is dropped before the boundary jumps into
		// the runtime's cancellation; keeping it leaked its text on every cancelled
		// call.
		grown := (expect_ok(memory_usage())?).heap_used - before
		if round == 0 or grown < least {
			least = grown
		}
	}

	if least > 4096 {
		return error(Error(
			f"heap grew at least {least} bytes in every round of 150 fetches cancelled while reading"
		))
	}
}
// expect-exit: 0
// expect-tests: passed=4 failed=0
// expect-stderr: HTTP stream handler fault: index 1000000 out of range for length 0; use get_or(index, default) to avoid the fault
// expect-stderr:   at http-fault-leak.ms:19 in faulting
// expect-stderr: HTTP stream handler fault: index 1000000 out of range for length 0; use get_or(index, default) to avoid the fault
// expect-stderr:   at http-fault-leak.ms:19 in faulting
// expect-stderr: HTTP stream handler fault: index 1000000 out of range for length 0; use get_or(index, default) to avoid the fault
// expect-stderr:   at http-fault-leak.ms:19 in faulting
// expect-stderr: HTTP stream handler fault: index 1000000 out of range for length 0; use get_or(index, default) to avoid the fault
// expect-stderr:   at http-fault-leak.ms:19 in faulting
// expect-stderr: HTTP stream handler fault: index 1000000 out of range for length 0; use get_or(index, default) to avoid the fault
// expect-stderr:   at http-fault-leak.ms:19 in faulting
// expect-stderr: HTTP stream handler fault: index 1000000 out of range for length 0; use get_or(index, default) to avoid the fault
// expect-stderr:   at http-fault-leak.ms:19 in faulting
// expect-stderr: HTTP stream handler fault: index 1000000 out of range for length 0; use get_or(index, default) to avoid the fault
// expect-stderr:   at http-fault-leak.ms:19 in faulting
// expect-stderr: HTTP stream handler fault: index 1000000 out of range for length 0; use get_or(index, default) to avoid the fault
// expect-stderr:   at http-fault-leak.ms:19 in faulting
// expect-stderr: HTTP stream handler fault: index 1000000 out of range for length 0; use get_or(index, default) to avoid the fault
// expect-stderr:   at http-fault-leak.ms:19 in faulting
// expect-stderr: HTTP stream handler fault: index 1000000 out of range for length 0; use get_or(index, default) to avoid the fault
// expect-stderr:   at http-fault-leak.ms:19 in faulting
// expect-stderr: HTTP stream handler fault: index 1000000 out of range for length 0; use get_or(index, default) to avoid the fault
// expect-stderr:   at http-fault-leak.ms:19 in faulting
// expect-stderr: HTTP stream handler fault: index 1000000 out of range for length 0; use get_or(index, default) to avoid the fault
// expect-stderr:   at http-fault-leak.ms:19 in faulting
// expect-stderr: HTTP stream handler fault: index 1000000 out of range for length 0; use get_or(index, default) to avoid the fault
// expect-stderr:   at http-fault-leak.ms:19 in faulting
// expect-stderr: HTTP stream handler fault: index 1000000 out of range for length 0; use get_or(index, default) to avoid the fault
// expect-stderr:   at http-fault-leak.ms:19 in faulting
// expect-stderr: HTTP stream handler fault: index 1000000 out of range for length 0; use get_or(index, default) to avoid the fault
// expect-stderr:   at http-fault-leak.ms:19 in faulting
// expect-stderr: HTTP stream handler fault: index 1000000 out of range for length 0; use get_or(index, default) to avoid the fault
// expect-stderr:   at http-fault-leak.ms:19 in faulting
// expect-stderr: HTTP stream handler fault: index 1000000 out of range for length 0; use get_or(index, default) to avoid the fault
// expect-stderr:   at http-fault-leak.ms:19 in faulting
// expect-stderr: HTTP stream handler fault: index 1000000 out of range for length 0; use get_or(index, default) to avoid the fault
// expect-stderr:   at http-fault-leak.ms:19 in faulting
// expect-stderr: HTTP stream handler fault: index 1000000 out of range for length 0; use get_or(index, default) to avoid the fault
// expect-stderr:   at http-fault-leak.ms:19 in faulting
// expect-stderr: HTTP stream handler fault: index 1000000 out of range for length 0; use get_or(index, default) to avoid the fault
// expect-stderr:   at http-fault-leak.ms:19 in faulting
// expect-stderr: HTTP stream handler fault: index 1000000 out of range for length 0; use get_or(index, default) to avoid the fault
// expect-stderr:   at http-fault-leak.ms:19 in faulting
// expect-stderr: HTTP stream handler fault: index 1000000 out of range for length 0; use get_or(index, default) to avoid the fault
// expect-stderr:   at http-fault-leak.ms:19 in faulting
// expect-stderr: HTTP stream handler fault: index 1000000 out of range for length 0; use get_or(index, default) to avoid the fault
// expect-stderr:   at http-fault-leak.ms:19 in faulting
// expect-stderr: HTTP stream handler fault: index 1000000 out of range for length 0; use get_or(index, default) to avoid the fault
// expect-stderr:   at http-fault-leak.ms:19 in faulting
// expect-stderr: HTTP stream handler fault: index 1000000 out of range for length 0; use get_or(index, default) to avoid the fault
// expect-stderr:   at http-fault-leak.ms:19 in faulting
// expect-stderr: HTTP stream handler fault: index 1000000 out of range for length 0; use get_or(index, default) to avoid the fault
// expect-stderr:   at http-fault-leak.ms:19 in faulting
// expect-stderr: HTTP stream handler fault: index 1000000 out of range for length 0; use get_or(index, default) to avoid the fault
// expect-stderr:   at http-fault-leak.ms:19 in faulting
// expect-stderr: HTTP stream handler fault: index 1000000 out of range for length 0; use get_or(index, default) to avoid the fault
// expect-stderr:   at http-fault-leak.ms:19 in faulting
// expect-stderr: HTTP stream handler fault: index 1000000 out of range for length 0; use get_or(index, default) to avoid the fault
// expect-stderr:   at http-fault-leak.ms:19 in faulting
// expect-stderr: HTTP stream handler fault: index 1000000 out of range for length 0; use get_or(index, default) to avoid the fault
// expect-stderr:   at http-fault-leak.ms:19 in faulting
// expect-stderr: HTTP stream handler fault: index 1000000 out of range for length 0; use get_or(index, default) to avoid the fault
// expect-stderr:   at http-fault-leak.ms:19 in faulting
// expect-stderr: HTTP stream handler fault: index 1000000 out of range for length 0; use get_or(index, default) to avoid the fault
// expect-stderr:   at http-fault-leak.ms:19 in faulting
// expect-stderr: HTTP stream handler fault: index 1000000 out of range for length 0; use get_or(index, default) to avoid the fault
// expect-stderr:   at http-fault-leak.ms:19 in faulting
// expect-stderr: HTTP stream handler fault: index 1000000 out of range for length 0; use get_or(index, default) to avoid the fault
// expect-stderr:   at http-fault-leak.ms:19 in faulting
// expect-stderr: HTTP stream handler fault: index 1000000 out of range for length 0; use get_or(index, default) to avoid the fault
// expect-stderr:   at http-fault-leak.ms:19 in faulting
// expect-stderr: HTTP stream handler fault: index 1000000 out of range for length 0; use get_or(index, default) to avoid the fault
// expect-stderr:   at http-fault-leak.ms:19 in faulting
// expect-stderr: HTTP stream handler fault: index 1000000 out of range for length 0; use get_or(index, default) to avoid the fault
// expect-stderr:   at http-fault-leak.ms:19 in faulting
// expect-stderr: HTTP stream handler fault: index 1000000 out of range for length 0; use get_or(index, default) to avoid the fault
// expect-stderr:   at http-fault-leak.ms:19 in faulting
// expect-stderr: HTTP stream handler fault: index 1000000 out of range for length 0; use get_or(index, default) to avoid the fault
// expect-stderr:   at http-fault-leak.ms:19 in faulting
// expect-stderr: HTTP stream handler fault: index 1000000 out of range for length 0; use get_or(index, default) to avoid the fault
// expect-stderr:   at http-fault-leak.ms:19 in faulting
// expect-stderr: HTTP stream handler fault: index 1000000 out of range for length 0; use get_or(index, default) to avoid the fault
// expect-stderr:   at http-fault-leak.ms:19 in faulting
// expect-stderr: HTTP stream handler fault: index 1000000 out of range for length 0; use get_or(index, default) to avoid the fault
// expect-stderr:   at http-fault-leak.ms:19 in faulting
// expect-stderr: HTTP stream handler fault: index 1000000 out of range for length 0; use get_or(index, default) to avoid the fault
// expect-stderr:   at http-fault-leak.ms:19 in faulting
// expect-stderr: HTTP stream handler fault: index 1000000 out of range for length 0; use get_or(index, default) to avoid the fault
// expect-stderr:   at http-fault-leak.ms:19 in faulting
// expect-stderr: HTTP stream handler fault: index 1000000 out of range for length 0; use get_or(index, default) to avoid the fault
// expect-stderr:   at http-fault-leak.ms:19 in faulting
// expect-stderr: HTTP stream handler fault: index 1000000 out of range for length 0; use get_or(index, default) to avoid the fault
// expect-stderr:   at http-fault-leak.ms:19 in faulting
// expect-stderr: HTTP stream handler fault: index 1000000 out of range for length 0; use get_or(index, default) to avoid the fault
// expect-stderr:   at http-fault-leak.ms:19 in faulting
// expect-stderr: HTTP stream handler fault: index 1000000 out of range for length 0; use get_or(index, default) to avoid the fault
// expect-stderr:   at http-fault-leak.ms:19 in faulting
// expect-stderr: HTTP stream handler fault: index 1000000 out of range for length 0; use get_or(index, default) to avoid the fault
// expect-stderr:   at http-fault-leak.ms:19 in faulting
// expect-stderr: HTTP stream handler fault: index 1000000 out of range for length 0; use get_or(index, default) to avoid the fault
// expect-stderr:   at http-fault-leak.ms:19 in faulting
// expect-stderr: HTTP stream handler fault: index 1000000 out of range for length 0; use get_or(index, default) to avoid the fault
// expect-stderr:   at http-fault-leak.ms:19 in faulting
// expect-stderr: HTTP stream handler fault: index 1000000 out of range for length 0; use get_or(index, default) to avoid the fault
// expect-stderr:   at http-fault-leak.ms:19 in faulting
// expect-stderr: HTTP stream handler fault: index 1000000 out of range for length 0; use get_or(index, default) to avoid the fault
// expect-stderr:   at http-fault-leak.ms:19 in faulting
// expect-stderr: HTTP stream handler fault: index 1000000 out of range for length 0; use get_or(index, default) to avoid the fault
// expect-stderr:   at http-fault-leak.ms:19 in faulting
// expect-stderr: HTTP stream handler fault: index 1000000 out of range for length 0; use get_or(index, default) to avoid the fault
// expect-stderr:   at http-fault-leak.ms:19 in faulting
// expect-stderr: HTTP stream handler fault: index 1000000 out of range for length 0; use get_or(index, default) to avoid the fault
// expect-stderr:   at http-fault-leak.ms:19 in faulting
// expect-stderr: HTTP stream handler fault: index 1000000 out of range for length 0; use get_or(index, default) to avoid the fault
// expect-stderr:   at http-fault-leak.ms:19 in faulting
// expect-stderr: HTTP stream handler fault: index 1000000 out of range for length 0; use get_or(index, default) to avoid the fault
// expect-stderr:   at http-fault-leak.ms:19 in faulting
// expect-stderr: HTTP stream handler fault: index 1000000 out of range for length 0; use get_or(index, default) to avoid the fault
// expect-stderr:   at http-fault-leak.ms:19 in faulting
// expect-stderr: HTTP stream handler fault: index 1000000 out of range for length 0; use get_or(index, default) to avoid the fault
// expect-stderr:   at http-fault-leak.ms:19 in faulting
// expect-stderr: HTTP stream handler fault: index 1000000 out of range for length 0; use get_or(index, default) to avoid the fault
// expect-stderr:   at http-fault-leak.ms:19 in faulting
// expect-stderr: HTTP stream handler fault: index 1000000 out of range for length 0; use get_or(index, default) to avoid the fault
// expect-stderr:   at http-fault-leak.ms:19 in faulting
// expect-stderr: HTTP stream handler fault: index 1000000 out of range for length 0; use get_or(index, default) to avoid the fault
// expect-stderr:   at http-fault-leak.ms:19 in faulting
// expect-stderr: HTTP stream handler fault: index 1000000 out of range for length 0; use get_or(index, default) to avoid the fault
// expect-stderr:   at http-fault-leak.ms:19 in faulting
// expect-stderr: HTTP stream handler fault: index 1000000 out of range for length 0; use get_or(index, default) to avoid the fault
// expect-stderr:   at http-fault-leak.ms:19 in faulting
// expect-stderr: HTTP stream handler fault: index 1000000 out of range for length 0; use get_or(index, default) to avoid the fault
// expect-stderr:   at http-fault-leak.ms:19 in faulting
// expect-stderr: HTTP stream handler fault: index 1000000 out of range for length 0; use get_or(index, default) to avoid the fault
// expect-stderr:   at http-fault-leak.ms:19 in faulting
// expect-stderr: HTTP stream handler fault: index 1000000 out of range for length 0; use get_or(index, default) to avoid the fault
// expect-stderr:   at http-fault-leak.ms:19 in faulting
// expect-stderr: HTTP stream handler fault: index 1000000 out of range for length 0; use get_or(index, default) to avoid the fault
// expect-stderr:   at http-fault-leak.ms:19 in faulting
// expect-stderr: HTTP stream handler fault: index 1000000 out of range for length 0; use get_or(index, default) to avoid the fault
// expect-stderr:   at http-fault-leak.ms:19 in faulting
// expect-stderr: HTTP stream handler fault: index 1000000 out of range for length 0; use get_or(index, default) to avoid the fault
// expect-stderr:   at http-fault-leak.ms:19 in faulting
// expect-stderr: HTTP stream handler fault: index 1000000 out of range for length 0; use get_or(index, default) to avoid the fault
// expect-stderr:   at http-fault-leak.ms:19 in faulting
// expect-stderr: HTTP stream handler fault: index 1000000 out of range for length 0; use get_or(index, default) to avoid the fault
// expect-stderr:   at http-fault-leak.ms:19 in faulting
// expect-stderr: HTTP stream handler fault: index 1000000 out of range for length 0; use get_or(index, default) to avoid the fault
// expect-stderr:   at http-fault-leak.ms:19 in faulting
// expect-stderr: HTTP stream handler fault: index 1000000 out of range for length 0; use get_or(index, default) to avoid the fault
// expect-stderr:   at http-fault-leak.ms:19 in faulting
// expect-stderr: HTTP stream handler fault: index 1000000 out of range for length 0; use get_or(index, default) to avoid the fault
// expect-stderr:   at http-fault-leak.ms:19 in faulting
// expect-stderr: HTTP stream handler fault: index 1000000 out of range for length 0; use get_or(index, default) to avoid the fault
// expect-stderr:   at http-fault-leak.ms:19 in faulting
// expect-stderr: HTTP stream handler fault: index 1000000 out of range for length 0; use get_or(index, default) to avoid the fault
// expect-stderr:   at http-fault-leak.ms:19 in faulting
// expect-stderr: HTTP stream handler fault: index 1000000 out of range for length 0; use get_or(index, default) to avoid the fault
// expect-stderr:   at http-fault-leak.ms:19 in faulting
// expect-stderr: HTTP stream handler fault: index 1000000 out of range for length 0; use get_or(index, default) to avoid the fault
// expect-stderr:   at http-fault-leak.ms:19 in faulting
// expect-stderr: HTTP stream handler fault: index 1000000 out of range for length 0; use get_or(index, default) to avoid the fault
// expect-stderr:   at http-fault-leak.ms:19 in faulting
// expect-stderr: HTTP stream handler fault: index 1000000 out of range for length 0; use get_or(index, default) to avoid the fault
// expect-stderr:   at http-fault-leak.ms:19 in faulting
// expect-stderr: HTTP stream handler fault: index 1000000 out of range for length 0; use get_or(index, default) to avoid the fault
// expect-stderr:   at http-fault-leak.ms:19 in faulting
// expect-stderr: HTTP stream handler fault: index 1000000 out of range for length 0; use get_or(index, default) to avoid the fault
// expect-stderr:   at http-fault-leak.ms:19 in faulting
// expect-stderr: HTTP stream handler fault: index 1000000 out of range for length 0; use get_or(index, default) to avoid the fault
// expect-stderr:   at http-fault-leak.ms:19 in faulting
// expect-stderr: HTTP stream handler fault: index 1000000 out of range for length 0; use get_or(index, default) to avoid the fault
// expect-stderr:   at http-fault-leak.ms:19 in faulting
// expect-stderr: HTTP stream handler fault: index 1000000 out of range for length 0; use get_or(index, default) to avoid the fault
// expect-stderr:   at http-fault-leak.ms:19 in faulting
// expect-stderr: HTTP stream handler fault: index 1000000 out of range for length 0; use get_or(index, default) to avoid the fault
// expect-stderr:   at http-fault-leak.ms:19 in faulting
// expect-stderr: HTTP stream handler fault: index 1000000 out of range for length 0; use get_or(index, default) to avoid the fault
// expect-stderr:   at http-fault-leak.ms:19 in faulting
// expect-stderr: HTTP stream handler fault: index 1000000 out of range for length 0; use get_or(index, default) to avoid the fault
// expect-stderr:   at http-fault-leak.ms:19 in faulting
// expect-stderr: HTTP stream handler fault: index 1000000 out of range for length 0; use get_or(index, default) to avoid the fault
// expect-stderr:   at http-fault-leak.ms:19 in faulting
// expect-stderr: HTTP stream handler fault: index 1000000 out of range for length 0; use get_or(index, default) to avoid the fault
// expect-stderr:   at http-fault-leak.ms:19 in faulting
// expect-stderr: HTTP stream handler fault: index 1000000 out of range for length 0; use get_or(index, default) to avoid the fault
// expect-stderr:   at http-fault-leak.ms:19 in faulting
// expect-stderr: HTTP stream handler fault: index 1000000 out of range for length 0; use get_or(index, default) to avoid the fault
// expect-stderr:   at http-fault-leak.ms:19 in faulting
// expect-stderr: HTTP stream handler fault: index 1000000 out of range for length 0; use get_or(index, default) to avoid the fault
// expect-stderr:   at http-fault-leak.ms:19 in faulting
// expect-stderr: HTTP stream handler fault: index 1000000 out of range for length 0; use get_or(index, default) to avoid the fault
// expect-stderr:   at http-fault-leak.ms:19 in faulting
// expect-stderr: HTTP stream handler fault: index 1000000 out of range for length 0; use get_or(index, default) to avoid the fault
// expect-stderr:   at http-fault-leak.ms:19 in faulting
// expect-stderr: HTTP stream handler fault: index 1000000 out of range for length 0; use get_or(index, default) to avoid the fault
// expect-stderr:   at http-fault-leak.ms:19 in faulting
// expect-stderr: HTTP stream handler fault: index 1000000 out of range for length 0; use get_or(index, default) to avoid the fault
// expect-stderr:   at http-fault-leak.ms:19 in faulting
// expect-stderr: HTTP stream handler fault: index 1000000 out of range for length 0; use get_or(index, default) to avoid the fault
// expect-stderr:   at http-fault-leak.ms:19 in faulting
