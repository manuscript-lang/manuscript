// conform: tags=stdlib-time,testing,tier-io
// conform: phase=test
// Regression tests for Round 9 runtime promise and stdlib time fixes:
// 1. Promise closure close() fault reports EIO and frees unwind state without leaking
// 2. promise_when_idle fault in wait() and wait_first() returns EIO instead of deadlocking
// 3. Zone POSIX footer rules saturate near max_int/min_int without Int overflow
import (
	Placement, Promise, PromiseOptions, promise, promise_when_idle,
	wait_first from "@std/concurrency/promise.ms",
	panic from "@std/core.ms",
	max_int, min_int from "@std/math/math.ms",
	expect_equal, expect_error, expect_true from "@std/test/test.ms",
	Timestamp from "@std/time.ms",
)

type BoomClose {
	x Int
}

fn move BoomClose.close() Void! {
	panic("close boom")
}

fn start_boom_here() Promise[Int] {
	b := BoomClose(x: 1)
	return promise(() => ok(b.x), options: PromiseOptions(placement: Placement.Here))
}

fn start_boom_idle() Promise[Int] {
	b := BoomClose(x: 2)
	return promise_when_idle(() => ok(b.x))
}

test "promise closure close() fault fails promise with EIO and does not leak" {
	e1 := expect_error(start_boom_here().wait())?
	expect_equal(e1.kind, "EIO")?
	expect_true(e1.message.contains("close boom"))?

	e2 := expect_error(start_boom_idle().wait())?
	expect_equal(e2.kind, "EIO")?
	expect_true(e2.message.contains("close boom"))?
}

test "promise_when_idle fault in wait and wait_first returns EIO instead of deadlocking" {
	p1 := promise_when_idle(
		() => {
			panic("idle wait boom")
			return ok(1)
		}
	)

	e1 := expect_error(p1.wait())?
	expect_equal(e1.kind, "EIO")?
	expect_true(e1.message.contains("idle wait boom"))?

	p2 := promise_when_idle(
		() => {
			panic("idle first boom")
			return ok(2)
		}
	)

	e2 := expect_error(wait_first([p2]))?
	expect_equal(e2.kind, "EIO")?
	expect_true(e2.message.contains("idle first boom"))?
}

test "zone footer DST rules do not overflow at max_int or min_int timestamps" {
	for zone in ["Europe/Paris", "Australia/Sydney", "America/New_York"] {
		hi := Timestamp(seconds: max_int, nanos: 0).calendar(zone)?
		expect_true(hi.zone != "")?

		lo := Timestamp(seconds: min_int, nanos: 0).calendar(zone)?
		expect_true(lo.zone != "")?
	}
}
