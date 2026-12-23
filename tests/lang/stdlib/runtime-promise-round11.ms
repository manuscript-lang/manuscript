// conform: tags=testing,tier-io
// conform: phase=run
// Regression tests for Round 11 promise runtime fixes:
// 1. Foreign promise_when_idle().wait() from Placement.Spread runs and returns its result
// 2. Cancelling a promise_when_idle parked on a pipe from a concurrent task wakes promptly
// 3. Concurrent p.cancel() with a parking close() and owner drop synchronizes without UAF
// 4. RSA-OAEP encrypt/decrypt on empty Bytes avoids NULL pointer UB
import (
	Bytes from "@std/bytes.ms",
	Placement, Promise, PromiseOptions, cancel_switch, promise,
	promise_when_idle, wait_all from "@std/concurrency/promise.ms",
	HashAlgorithm, public_key_der, rsa_decrypt, rsa_encrypt, rsa_generate
	from "@std/crypto/crypto.ms",
	pipe from "@std/io/io.ms",
	expect_equal, expect_error, expect_true from "@std/test/test.ms",
	milliseconds, monotonic, sleep from "@std/time.ms",
)

type SlowClose {
	delay_ms Int
}

fn move SlowClose.close() Void! {
	sleep(milliseconds(self.delay_ms)).wait()?
}

fn check_foreign_deferred_ok() Void! {
	foreign := promise_when_idle(() => ok(42))

	worker := promise(
		() => {
			v := foreign.wait()?
			return ok(v)
		},
		options: PromiseOptions(placement: Placement.Spread),
	)

	expect_equal((worker.wait()?), 42)?
}

fn check_cancel_inline_deferred_here() Void! {
	var ch = pipe[Int](1)
	w := ch.writer()
	var rx = ch.reader()
	p := promise_when_idle(() => rx.next())

	canceller := promise[Void](
		() => {
			sleep(milliseconds(20)).wait()?
			p.cancel()
			return ok()
		},
		options: PromiseOptions(placement: Placement.Here),
	)

	start := monotonic()
	err := expect_error(p.wait())?
	expect_equal(err.kind, "ECANCELED")?
	expect_true(monotonic().difference(start).to_milliseconds() < 2000)?
	canceller.wait()?
	// Verify caller task was not poisoned by cancelling p.
	sleep(milliseconds(5)).wait()?
	w.close()?
}

fn check_cancel_inline_deferred_queued() Void! {
	var ch = pipe[Int](1)
	w := ch.writer()
	var rx = ch.reader()
	p := promise_when_idle(() => rx.next())

	canceller := promise[Void](
		() => {
			sleep(milliseconds(20)).wait()?
			p.cancel()
			return ok()
		}
	)

	start := monotonic()
	err := expect_error(p.wait())?
	expect_equal(err.kind, "ECANCELED")?
	expect_true(monotonic().difference(start).to_milliseconds() < 2000)?
	canceller.wait()?
	w.close()?
}

fn make_slow_deferred() Promise[Int] {
	s := SlowClose(delay_ms: 40)
	return promise_when_idle(() => ok(s.delay_ms))
}

fn drop_while_cancelling() Promise[Void]! {
	c := cancel_switch()
	_p := make_slow_deferred().with(options: PromiseOptions(cancel: c.signal()))
	canceller := promise[Void](
		() => {
			sleep(milliseconds(5)).wait()?
			c.cancel()
			return ok()
		},
		options: PromiseOptions(placement: Placement.Here),
	)

	// At ~5ms, canceller fires c.cancel() and parks inside SlowClose.close() for 40ms.
	// At ~15ms, this function returns and drops _p; ms_promise_end must wait for
	// SlowClose.close() to finish before freeing the cell.
	sleep(milliseconds(15)).wait()?
	return ok(canceller)
}

fn check_slow_close_cancel_and_drop() Void! {
	start := monotonic()
	canceller := drop_while_cancelling()?
	elapsed := monotonic().difference(start).to_milliseconds()
	expect_true(elapsed >= 30)?
	canceller.wait()?
	expect_equal((wait_all([promise(() => ok(1)), promise(() => ok(2))])?), [1, 2])?
}

fn check_rsa_oaep_empty() Void! {
	priv := rsa_generate(2048)?
	pub := public_key_der(priv)?
	empty := Bytes()
	ct := rsa_encrypt(pub, HashAlgorithm.Sha256, empty)?
	pt := rsa_decrypt(priv, HashAlgorithm.Sha256, ct)?
	expect_equal(pt.length(), 0)?
}

fn main() Void! {
	check_foreign_deferred_ok()?
	check_cancel_inline_deferred_here()?
	check_cancel_inline_deferred_queued()?
	check_slow_close_cancel_and_drop()?
	check_rsa_oaep_empty()?
	print("ok")
}
