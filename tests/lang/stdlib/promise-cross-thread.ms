// conform: tags=testing,tier-io
// conform: phase=test
import (
	Placement,
	Promise,
	PromiseOptions,
	complete,
	deferred,
	promise,
	wait_all,
	wait_first from "@std/concurrency/promise.ms",
	expect_equal from "@std/test/test.ms",
	sleep from "@std/time.ms",
)

type Wide {
	a Int
	b Int
	c Int
	d Int
}

fn spin(n Int) Int {
	var s = 0
	for i in 0..n {
		s += i % 7
	}
	return s
}

fn work(k Int) Int! {
	return ok(spin(2000000) + k)
}

fn after(first &Promise[Int]) Int! {
	return ok(first.wait()? + 1)
}

fn make(k Int) Promise[Int]! {
	return ok(promise(() => work(k)))
}

// An idle thread may take a promise while the promises it uses belong to another
// thread's table, so these waits must not depend on where the work ran. Each shape is
// repeated so that some runs cross threads.
test "a promise waits on a promise made by another thread" {
	base := spin(2000000)
	var total = 0

	for k in 0..12 {
		first := promise(() => work(k))
		second := promise(() => after(first))
		total += second.wait()?
	}

	expect_equal(total, 12 * (base + 1) + 66)?
}

test "a promise returned by a promise is waited by its caller" {
	base := spin(2000000)
	var total = 0

	for k in 0..12 {
		outer := promise(() => make(k))
		inner := outer.wait()?
		total += inner.wait()?
	}

	expect_equal(total, 12 * base + 66)?
}

test "wait_all and wait_first accept promises of several threads" {
	base := spin(2000000)
	var inners = List[Promise[Int]]()

	for k in 0..6 {
		outer := promise(() => make(k))
		inners.append(outer.wait()?)
	}

	all := wait_all(inners)?
	expect_equal(all.length(), 6)?
	expect_equal(all[5], base + 5)?

	var more = List[Promise[Int]]()

	for k in 0..4 {
		outer := promise(() => make(k))
		more.append(outer.wait()?)
	}

	first := wait_first(more)?
	expect_equal(first >= base, true)?
}

fn long_sleep() Promise[Void]! {
	return ok(sleep(60.seconds()))
}

fn deferred_error() Promise[Void]! {
	return ok(
		deferred[Void](
			id => complete[Void](id, error(Error("should stay deferred")))
		)
	)
}

test "wait_first runs a local deferred input beside a foreign promise" {
	for k in 0..8 {
		outer := promise(() => long_sleep())

		// Give idle threads work to take while this thread computes; the result is
		// checked.
		busy := spin(2000000)
		expect_equal(busy >= 0, true)?

		remote := (outer.wait()?).with(options: PromiseOptions(timeout: 1.seconds()))
		local := deferred[Void](id => complete[Void](id, ok()))
		wait_first([local, remote])?
	}
}

test "wait_first returns a ready input before foreign deferred work" {
	for k in 0..8 {
		outer := promise(() => deferred_error())
		busy := spin(2000000)
		expect_equal(busy >= 0, true)?

		remote := outer.wait()?
		ready := promise[Void](() => ok())
		while not ready.done() {
			continue
		}
		wait_first([remote, ready])?
	}
}

test "spread promises return small and large values and cancel promptly" {
	var sum = 0

	for k in 0..16 {
		small := promise(
			() => ok(k + 1),
			options: PromiseOptions(placement: Placement.Spread),
		)
		wide := promise(
			() => ok(Wide(a: k, b: k + 1, c: k + 2, d: k + 3)),
			options: PromiseOptions(placement: Placement.Spread),
		)
		sum += small.wait()?
		got := wide.wait()?
		expect_equal(got.d, k + 3)?
	}

	expect_equal(sum, 136)?

	// Immediate cancel / short timeout on Spread promises must never drop the cancel
	// before MAIL_STARTED arrives.
	for k in 0..24 {
		sleeper := promise(
			() => sleep(30.seconds()).wait(),
			options: PromiseOptions(
				placement: Placement.Spread,
				timeout: 1.milliseconds(),
			),
		)
		if k % 2 == 0 {
			sleeper.cancel()
		}
		outcome := sleeper.wait()
		expect_equal(outcome.is_error(), true)?
	}
}

test "queued promise with timeout completes without stalling" {
	var total = 0

	for k in 0..20 {
		p := promise(
			() => ok(k),
			options: PromiseOptions(timeout: 5.seconds()),
		)
		total += p.wait()?
	}

	expect_equal(total, 190)?
}

test "wait_all preserves optional null and non-null values in order" {
	var list = List[Promise[Int?]]()

	for k in 0..8 {
		list.append(
			promise(
				() => if k % 2 == 0 { ok(null) } else { ok(k * 10) }
			)
		)
	}

	values := wait_all(list)?
	expect_equal(values.length(), 8)?
	expect_equal(values[0], null)?
	expect_equal(values[1], 10)?
	expect_equal(values[6], null)?
	expect_equal(values[7], 70)?
}
// expect-exit: 0
// expect-tests: passed=8 failed=0
