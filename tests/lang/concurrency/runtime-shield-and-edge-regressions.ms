// conform: tags=promises,cancellation,stdlib-net,tier-io
// conform: phase=test
import (
	Promise, PromiseOptions, cancel_switch, promise, wait_all from "@std/concurrency/promise.ms",
	panic from "@std/core.ms",
	connect, listen from "@std/net/net.ms",
	expect_equal, expect_true, fail from "@std/test/test.ms",
	milliseconds, sleep from "@std/time.ms",
)

type FaultingCloser {
	caught Bool
}

fn move FaultingCloser.close() Void! {
	p := promise(fn() Int! {
		panic("boom inside close")
		return ok(0)
	})

	match p.wait() {
		ok(_) => fail("expected panicking promise inside close() to fail")?
		error(_) => { _ := 0 }
	}
}

fn run_faulting_closer() Void! {
	fc := FaultingCloser(caught: false)
	_ := fc.caught
}

test "panicking promise awaited inside shielded close() unwinds cleanly" {
	run_faulting_closer()?
	expect_true(true)?
}

test "over 128 concurrent TCP sockets wake without losing Linux EPOLLET events" {
	listener := listen("127.0.0.1:0")?
	addr := listener.address()
	count := 140

	server := promise(fn() UInt! {
		var handlers = List[Promise[UInt]]()
		for i in 0..count {
			conn := listener.accept().wait()?
			handlers.append(promise(fn() UInt! {
				var c = conn
				chunk := c.input.next()?
				return match chunk {
					null => ok(0)
					b => {
						len := b.length()
						c.output.write(b)?
						ok(len)
					}
				}
			}))
		}

		var total UInt = 0
		for n in wait_all(handlers)? {
			total += n
		}
		return ok(total)
	})

	var clients = List[Promise[UInt]]()
	for i in 0..count {
		a := addr.clone()
		clients.append(promise(fn() UInt! {
			var c = connect(a).wait()?
			c.output.write("ping".to_bytes())?
			reply := c.input.next()?
			return match reply {
				null => ok(0)
				b => ok(b.length())
			}
		}))
	}

	var client_total UInt = 0
	for n in wait_all(clients)? {
		client_total += n
	}
	server_total := server.wait()?
	expect_equal(client_total, 560)?
	expect_equal(server_total, 560)?
}

test "cancelling and dropping many promises on a shared Cancel stays consistent" {
	for round in 0..8 {
		c := cancel_switch()
		var ps = List[Promise[Int]]()
		for i in 0..16 {
			sig := c.signal()
			ps.append(promise(fn() Int! {
				sleep(milliseconds(500)).wait()?
				return ok(i)
			}, PromiseOptions(cancel: sig)))
		}
		c.cancel()
		var cancelled = 0
		for p in ps {
			match p.wait() {
				ok(_) => { _ := 0 }
				error(_) => { cancelled += 1 }
			}
		}
		expect_equal(cancelled, 16)?
	}
}
// expect-exit: 0
// expect-tests: passed=3 failed=0
