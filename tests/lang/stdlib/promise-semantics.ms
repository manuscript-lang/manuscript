// conform: tags=testing,tier-io
// conform: phase=test
import (
	Promise,
	PromiseOptions,
	cancel_switch,
	promise,
	wait_all,
	wait_first from "@std/concurrency/promise.ms",
	panic from "@std/core.ms",
	expect_equal, expect_error, expect_ok, expect_true from "@std/test/test.ms",
	milliseconds, nanoseconds, sleep from "@std/time.ms",
)

fn report(reason &Error) String {
	if reason.kind == "EIO" {
		return reason.details["report"].split("\n")[0].clone()
	}
	return reason.message.clone()
}

fn forever() Int {
	for i in 0..600 {
		void sleep(milliseconds(100)).wait()
	}
	return 0
}

test "a fault inside a promise ends only that promise" {
	broken := promise(() => ok(panic("promise fault")))
	fine := promise(() => ok(7))
	reason := expect_error(broken.wait())?
	expect_equal(report(reason), "promise fault")?
	expect_equal(expect_ok(fine.wait())?, 7)?
}

fn fault_at(index Int) Int! {
	empty List[Int] := []
	return ok(empty[index])
}

// Faults on different scheduler threads leave their guards at the same moment. They
// once shared one message cell, so a report came back empty or from another promise,
// and a string was released twice.
test "promises faulting on several threads each report their own fault" {
	for round in 0..100 {
		var batch List[Promise[Int]] = []
		for i in 0..200 {
			batch.append(promise(() => fault_at(round * 1000 + i + 1)))
		}

		for i in 0..batch.length() {
			reason := expect_error(batch[i].wait())?
			text := report(reason)
			expect_true(text.contains(
				f"index {round * 1000 + (i.to_int() or 0) + 1} out of range"
			))?
		}
	}
}

test "a timed out wait reports Timeout and cancels the work" {
	slow := promise(
		() => ok(forever()), options: PromiseOptions(timeout: milliseconds(20))
	)
	reason := expect_error(slow.wait())?
	expect_equal(reason.kind, "ETIMEDOUT")?
}

test "wait_all keeps order and wait_first returns the first result" {
	all := wait_all([promise(() => ok(1)), promise(() => ok(2)), promise(() => ok(3))])
	expect_equal(expect_ok(all)?, [1, 2, 3])?

	first := wait_first([promise(() => ok(forever())), promise(() => ok(4))])
	expect_equal(expect_ok(first)?, 4)?
}

test "wait_all ends at the first failure in time, not list order" {
	results := wait_all(
		[
			promise(() => ok(forever())),
			promise[Int](() => error(Error("boom", kind: "EFAIL")))
		]
	)
	reason := expect_error(results)?
	expect_equal(reason.kind, "EFAIL")?
}

test "wait_all keeps order when later promises finish first" {
	slow := promise(
		() => {
			void sleep(milliseconds(30)).wait()
			return ok(1)
		}
	)

	(
		expect_equal(
			expect_ok(wait_all([slow, promise(() => ok(2)), promise(() => ok(3))]))?,
			[1, 2, 3]
		)?
	)
}

test "a second wait reports that the result was taken" {
	work := promise(() => ok(5))
	expect_equal(expect_ok(work.wait())?, 5)?

	again := expect_error(work.wait())?
	expect_equal(again.kind, "EBADF")?
}

test "a negative timeout waits no time instead of waiting forever" {
	slow := promise(
		() => ok(forever()), options: PromiseOptions(timeout: nanoseconds(-1))
	)
	reason := expect_error(slow.wait())?
	expect_equal(reason.kind, "ETIMEDOUT")?
}

test "a timeout counts from construction, so a late wait still reports Timeout" {
	slow := promise(
		() => ok(forever()), options: PromiseOptions(timeout: milliseconds(20))
	)

	// The timeout fires on its own, with no wait on the promise; a loaded machine may
	// be late.
	var polls = 0

	while not slow.done() and polls < 5000 {
		void sleep(milliseconds(2)).wait()
		polls += 1
	}

	expect_true(slow.done())?

	reason := expect_error(slow.wait())?
	expect_equal(reason.kind, "ETIMEDOUT")?
}

test "a promise from another call takes its limit with with" {
	quiet := sleep(milliseconds(5000)).with(
		options: PromiseOptions(timeout: milliseconds(20))
	)
	reason := expect_error(quiet.wait())?
	expect_equal(reason.kind, "ETIMEDOUT")?
}

test "a result that arrives before the limit is kept" {
	quick := promise(() => ok(9), options: PromiseOptions(timeout: milliseconds(5000)))
	expect_equal(expect_ok(quick.wait())?, 9)?
}

test "cancel ends unfinished work and wait reports Cancelled" {
	slow := promise(() => ok(forever()))
	slow.cancel()

	reason := expect_error(slow.wait())?
	expect_equal(reason.kind, "ECANCELED")?
	expect_equal(reason.message, "cancelled")?
}

test "one Cancel switch cancels every promise made with its signal" {
	stop := cancel_switch()
	options := PromiseOptions(cancel: stop.signal())
	a := promise(() => ok(forever()), options: options.clone())
	b := promise(() => ok(forever()), options: options.clone())
	slept := sleep(milliseconds(5000)).with(options: options.clone())
	stop.cancel()

	for p in [a, b] {
		reason := expect_error(p.wait())?
		expect_equal(reason.message, "cancelled")?
	}

	reason := expect_error(slept.wait())?
	expect_equal(reason.message, "cancelled")?
}

fn finish_with(options &PromiseOptions) Int {
	done := promise(() => ok(2), options: options)
	return done.wait().get_or(0)
}

test "a finished promise leaves its switch, and a promise in its slot is not cancelled" {
	stop := cancel_switch()
	options := PromiseOptions(cancel: stop.signal())
	a := promise(() => ok(forever()), options: options.clone())
	expect_equal(finish_with(options.clone()), 2)?

	c := promise(() => ok(forever()), options: options.clone())
	expect_equal(finish_with(options.clone()), 2)?

	fresh := sleep(milliseconds(20))
	stop.cancel()

	for p in [a, c] {
		reason := expect_error(p.wait())?
		expect_equal(reason.message, "cancelled")?
	}

	expect_ok(fresh.wait())?
}

test "a promise made with a signal that already fired is cancelled at once" {
	stop := cancel_switch()
	stop.cancel()

	late := promise(() => ok(forever()), options: PromiseOptions(cancel: stop.signal()))
	reason := expect_error(late.wait())?
	expect_equal(reason.message, "cancelled")?
}

test "a signal reports whether its switch fired, and a finished promise keeps its result" {
	stop := cancel_switch()
	signal := stop.signal()
	done := promise(() => ok(3), options: PromiseOptions(cancel: stop.signal()))
	expect_equal(expect_ok(done.wait())?, 3)?
	expect_equal(signal.cancelled(), false)?
	stop.cancel()
	expect_equal(signal.cancelled(), true)?
}

test "dropping the switch cancels nothing" {
	slow := promise(
		() => ok(4), options: PromiseOptions(cancel: cancel_switch().signal())
	)
	expect_equal(expect_ok(slow.wait())?, 4)?
}

test "a replacement cancel signal detaches the previous switch" {
	first := cancel_switch()
	second := cancel_switch()
	slow := sleep(milliseconds(5000)).with(
		options: PromiseOptions(cancel: first.signal())
	).with(options: PromiseOptions(cancel: second.signal()))
	first.cancel()
	expect_equal(slow.done(), false)?
	second.cancel()

	reason := expect_error(slow.wait())?
	expect_equal(reason.kind, "ECANCELED")?
}

fn ignore_inner(inner &Promise[Int]) Int! {
	return ok(1)
}

fn nap(ms Int) Int! {
	void sleep(milliseconds(ms)).wait()
	return ok(ms)
}

test "a promise that ends holding an unfinished promise cancels it instead of hanging" {
	for round in 0..20 {
		inner := promise(() => nap(100000))
		outer := promise(() => ignore_inner(inner))
		expect_equal(expect_ok(outer.wait())?, 1)?
	}
}

test "waiting in creation, reverse and interleaved order returns every promise's own value" {
	var made List[Promise[Int]] = []
	for i in 0..64 {
		made.append(promise(() => ok(i * 3)))
	}

	// Oldest first, then newest first, then from the middle outward.
	for i in 0..16 {
		(expect_equal(expect_ok(made[i].wait())?, i * 3)?)
	}

	var j = 63

	while j >= 48 {
		(expect_equal(expect_ok(made[j].wait())?, j * 3)?)
		j -= 1
	}

	for i in 16..48 {
		(expect_equal(expect_ok(made[i].wait())?, i * 3)?)
	}
}

fn nap_for(ms Int) Int! {
	sleep(milliseconds(ms)).wait()?
	return ok(ms)
}

test "wait_all over thousands of promises finishing at different times keeps list order" {
	var made List[Promise[Int]] = []
	for i in 0..3000 {
		made.append(promise(() => nap_for(1 + (i * 7) % 23)))
	}

	values := expect_ok(wait_all(made))?
	for i in 0..3000 {
		expect_equal(values[i], 1 + (i * 7) % 23)?
	}
}

fn nap_all(count, ms Int) List[Int]! {
	var made List[Promise[Int]] = []
	for i in 0..count {
		made.append(promise(() => nap_for(ms)))
	}
	return wait_all(made)
}

// A wait cut short while it waits for a set of promises must release that set: the
// rounds reuse it, and the last wait_all still finishes.
test "a wait_all cancelled by a timeout leaves later wait_all calls working" {
	for round in 0..50 {
		outer := promise(
			() => nap_all(20, 1000), options: PromiseOptions(timeout: milliseconds(5))
		)
		reason := expect_error(outer.wait())?
		expect_equal(reason.kind, "ETIMEDOUT")?
	}

	var quick List[Promise[Int]] = []
	for i in 0..20 {
		quick.append(promise(() => nap_for(1)))
	}
	(
		expect_equal(
			expect_ok(wait_all(quick))?,
			[1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1]
		)?
	)
}

test "wait_all returns an already-failed sibling error instead of cancellation" {
	slow := promise(() => nap_for(50))
	boom := promise[Int](() => error(Error("sibling boom", kind: "EBOOM")))
	sleep(milliseconds(5))
	reason := expect_error(wait_all([slow, boom]))?
	expect_equal(reason.kind, "EBOOM")?
	expect_equal(reason.message, "sibling boom")?
}
// expect-exit: 0
// expect-tests: passed=23 failed=0
