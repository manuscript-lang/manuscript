// conform: tags=testing,tier-io
// conform: phase=run
// Regression tests for Round 10 promise runtime fixes (run in main() where
// ms_task_count() == 1 so promise_when_idle genuinely creates FLAG_DEFERRED promises):
// 1. Cancelling/dropping an unrun deferred promise with a faulting close() does not fault caller
// 2. Discarded result close() fault during closure-drop fault returns EIO without faulting caller
// 3. Cancel signal interrupts Placement.Any and promise_when_idle promises promptly
// 4. PromiseOptions(timeout) interrupts promise_when_idle parked on ms_token_park (pipe)
// 5. Cancelling a foreign deferred promise does not poison the caller task on another isolate
import (
	Placement, Promise, PromiseOptions, cancel_switch, promise,
	promise_when_idle from "@std/concurrency/promise.ms",
	panic from "@std/core.ms",
	pipe from "@std/io/io.ms",
	expect_equal, expect_error, expect_true from "@std/test/test.ms",
	milliseconds, monotonic, seconds, sleep from "@std/time.ms",
)

type CapBomb {
	id Int
}

fn move CapBomb.close() Void! {
	panic("cap close boom")
}

type ResBomb {
	id Int
}

fn move ResBomb.close() Void! {
	panic("res close boom")
}

fn make_deferred_bomb() Promise[Int] {
	b := CapBomb(id: 1)
	return promise_when_idle(() => ok(b.id))
}

fn make_both_bombs() Promise[ResBomb] {
	c := CapBomb(id: 1)

	return promise_when_idle(
		() => {
			void c.id
			return ok(ResBomb(id: 2))
		}
	)
}

fn drop_unrun_deferred_bomb() Void {
	_p := make_deferred_bomb()
}

fn check_unrun_deferred_bomb_cancel_and_drop() Void! {
	p1 := make_deferred_bomb()
	p1.cancel()

	e1 := expect_error(p1.wait())?
	expect_equal(e1.kind, "ECANCELED")?
	drop_unrun_deferred_bomb()
	expect_equal(1 + 1, 2)?
}

fn check_discarded_result_close_fault() Void! {
	err := expect_error(make_both_bombs().wait())?
	expect_equal(err.kind, "EIO")?
	expect_true(err.message.contains("cap close boom"))?
}

fn check_cancel_signal_promptness() Void! {
	c1 := cancel_switch()

	p1 := promise(
		() => {
			sleep(seconds(10)).wait()?
			return ok(1)
		},
		options: PromiseOptions(cancel: c1.signal()),
	)

	canceller1 := promise[Void](
		() => {
			sleep(milliseconds(20)).wait()?
			c1.cancel()
			return ok()
		},
		options: PromiseOptions(placement: Placement.Here),
	)

	start1 := monotonic()
	e1 := expect_error(p1.wait())?
	expect_equal(e1.kind, "ECANCELED")?
	expect_true(monotonic().difference(start1).to_milliseconds() < 2000)?
	canceller1.wait()?

	c2 := cancel_switch()

	// Construct promise_when_idle while ms_task_count() == 1 before spawning
	// canceller2.
	p2 := promise_when_idle(
		() => {
			sleep(seconds(10)).wait()?
			return ok(2)
		}
	).with(options: PromiseOptions(cancel: c2.signal()))

	canceller2 := promise[Void](
		() => {
			sleep(milliseconds(20)).wait()?
			c2.cancel()
			return ok()
		},
		options: PromiseOptions(placement: Placement.Here),
	)

	start2 := monotonic()
	e2 := expect_error(p2.wait())?
	expect_equal(e2.kind, "ECANCELED")?
	expect_true(monotonic().difference(start2).to_milliseconds() < 2000)?
	canceller2.wait()?
}

fn check_pipe_timeout_deferred() Void! {
	var ch = pipe[Int](1)
	w := ch.writer()
	var rx = ch.reader()
	p := promise_when_idle(() => rx.next()).with(
		options: PromiseOptions(timeout: milliseconds(20))
	)
	start := monotonic()
	err := expect_error(p.wait())?
	expect_equal(err.kind, "ETIMEDOUT")?
	expect_true(monotonic().difference(start).to_milliseconds() < 2000)?
	w.close()?
}

fn check_foreign_deferred_cancel() Void! {
	foreign := promise_when_idle(
		() => {
			sleep(seconds(10)).wait()?
			return ok(1)
		}
	).with(options: PromiseOptions(timeout: milliseconds(20)))

	worker := promise(
		() => {
			err := expect_error(foreign.wait())?
			expect_equal(err.kind, "ETIMEDOUT")?
			sleep(milliseconds(5)).wait()?
			return ok(42)
		},
		options: PromiseOptions(placement: Placement.Spread),
	)

	expect_equal((worker.wait()?), 42)?
}

fn main() Void! {
	check_unrun_deferred_bomb_cancel_and_drop()?
	check_discarded_result_close_fault()?
	check_cancel_signal_promptness()?
	check_pipe_timeout_deferred()?
	check_foreign_deferred_cancel()?
	print("ok")
}
