import (
	panic from "@std/core.ms",
	Duration from "@std/time.ms",

	msrt_cancel_fire, msrt_cancel_fired, msrt_cancel_free, msrt_cancel_new,
	msrt_group_free, msrt_group_join, msrt_group_new, msrt_group_next, msrt_group_poll,
	msrt_promise_cancel, msrt_promise_close, msrt_promise_defer, msrt_promise_done,
	msrt_promise_drop, msrt_promise_fault_report, msrt_promise_limit,
	msrt_promise_on_cancel, msrt_promise_put, msrt_promise_result,
	msrt_promise_run_watched, msrt_promise_spawn, msrt_promise_take, msrt_promise_wait,
	msrt_promise_wait_any from "@std/internal/abi/runtime.ms",
)

// Promises: operations whose results are taken once with `wait()`.
//
// `promise(() => ...)` starts work eagerly on a thread the runtime picks, and `wait()`
// takes its result. Stream reads may defer work until the wait. Any function can wait
// internally, even if it returns a value directly.
//
// Dropping a promise that has not finished cancels it and waits for it to end, so work
// you start never outlives the values it uses. A promise only reads what it captures,
// so concurrent code never changes a shared value. To change shared state, give it one
// owner and send it values over a `pipe`.
//
// <!-- manuscript-example: {"mode":"fragment","given":["text String"]} -->
// ```manuscript
// import PromiseOptions, promise from "@std/concurrency/promise.ms"
// import read_file from "@std/os/fs.ms"
//
// fn count_words(text &String) UInt! {
//     return ok(text.split(" ").length())
// }
//
// config := read_file("config.json")  // Promise[Bytes], already running
// words := promise(
//     () => count_words(text), options: PromiseOptions(timeout: 5.seconds())
// )  // may run on another thread, ends with ETIMEDOUT after 5 s
// bytes := config.wait()?
// total := words.wait()?
// print(f"{bytes.length()} bytes, {total} words")
// ```

// An operation with one result. `wait` takes the result once, and a stream read may
// defer its work until the wait. Dropping an unfinished promise cancels it and waits
// for it to end. A promise that is never used or waited on is a warning.
export opaque type Promise[T] {
	// The runtime slot of this promise: a generation and an index, never reused while
	// this id is live.
	id Int
}

// Waits for the result and moves it out. It can return:
//
// - the operation's own error;
// - `EIO`, when the work faulted (the report is in `details["report"]`);
// - `ECANCELED`, when the work was cancelled;
// - `EBADF`, when an earlier wait already took the result;
// - `ETIMEDOUT`, once the promise's `timeout` option has passed, which also cancelled
//   the work.
fn Promise[T].wait() T! {
	taken := msrt_promise_result[Slot[T]](self.id)
	if taken != null { return ok(taken.value) }

	how := wait_outcome(msrt_promise_wait(self.id, -1))

	if how == WaitOutcome.Done {
		late := msrt_promise_take[Slot[T]](self.id)
		if late != null { return ok(late.value) }

		return error(outcome(self.id, WaitOutcome.Taken))
	}

	return error(failure(self.id, how))
}

// Applies `options` to a promise made elsewhere (`read_file`, `fetch`, `sleep`,
// `exec`) and returns it, so
// `read_file(path).with(options: PromiseOptions(timeout: 5.seconds())).wait()` bounds
// the read. The timeout counts from now. A provided cancel signal replaces the previous
// one.
fn hold Promise[T].with(options &PromiseOptions = PromiseOptions()) &Promise[T] {
	limit(self.id, options)
	return self
}

// Asks the work to stop at its next wait; `wait` then reports `ECANCELED`. It
// returns at once, and dropping the promise waits for the work to end. A finished
// promise is unchanged.
fn Promise[T].cancel() Void {
	msrt_promise_cancel(self.id)
}

// Reports whether the work has finished, however it ended. It never waits.
fn Promise[T].done() Bool {
	return msrt_promise_done(self.id)
}

// Dropping a promise ends it: unfinished work is cancelled and waited for, and a
// result nobody took is dropped, which closes what it holds.
fn move Promise[T].close() Void! {
	if msrt_promise_close(self.id) {
		void msrt_promise_take[Slot[T]](self.id)
		msrt_promise_drop(self.id)
	}
}

// Which thread runs a promise's work.
export enum Placement {
	// A thread the runtime picks: queued on the calling thread for an idle one to take.
	Any
	// The least loaded thread at once, starting a thread when the limit allows. For
	// long-lived work that should use every core, such as one serving worker per core.
	Spread
	// A task on the calling thread. Use it for work that uses values bound to this
	// thread (a network handle, a connection, a socket) and only waits (on a file, a
	// socket, a child process). Work that computes blocks the thread.
	Here
}

// What bounds a promise, fixed when it is made. `timeout` counts from construction and
// is enforced whether or not anyone waits; when it passes, the work is cancelled and
// `wait` reports `ETIMEDOUT`. A negative timeout means no time at all.
export type PromiseOptions {
	// How long the work may run, counted from construction; `null` means no limit.
	timeout Duration?
	// When this signal's `Cancel` fires, the work is cancelled and `wait` reports
	// `ECANCELED`. Applying a signal to an existing promise replaces its previous
	// signal; null leaves it unchanged.
	cancel Signal?
	// Which thread runs the work.
	placement Placement = Placement.Any
}

// A switch that cancels every promise made with its `signal()`. `cancel()` never
// waits; the work stops at its next wait and `wait` reports `ECANCELED`. Dropping the
// switch does not cancel anything: promises made with its signals keep running.
export opaque type Cancel {
	// The runtime slot of this switch: a generation and an index.
	id Int
}

// Returns a handle for `PromiseOptions(cancel: ...)`. Make as many as you need.
fn Cancel.signal() Signal {
	return Signal(id: self.id)
}

// Cancels every promise made with a signal of this switch, now and later. Calling it
// again is safe.
fn Cancel.cancel() Void {
	msrt_cancel_fire(self.id)
}

// Frees the switch. Promises made with its signals keep running, but the switch can no
// longer cancel them.
fn move Cancel.close() Void! {
	msrt_cancel_free(self.id)
}

// Returns a new switch that has not fired.
export fn cancel_switch() Cancel {
	return Cancel(id: msrt_cancel_new())
}

// A copyable handle to a `Cancel`, passed in `PromiseOptions`. Once its `Cancel` has
// fired, it reads as cancelled for good, even after the `Cancel` is closed or dropped.
// A `Cancel` that never fired reads as not cancelled once it is gone.
export opaque type Signal {
	// The slot of the `Cancel` it belongs to; a freed slot never matches.
	id Int
}

// Reports whether the switch has fired. Use it in work that loops without waiting.
fn Signal.cancelled() Bool {
	return msrt_cancel_fired(self.id)
}

// How `msrt_promise_wait` ended: the result is ready, the operation failed with its own
// error, the wait timed out or was cancelled, the result was already taken, or a fault
// inside the promise.
enum WaitOutcome {
	Done
	OwnError
	TimedOut
	Cancelled
	Taken
	Fault
}

fn wait_outcome(code Int) WaitOutcome {
	return match code {
		0 => WaitOutcome.Done
		1 => WaitOutcome.OwnError
		2 => WaitOutcome.TimedOut
		3 => WaitOutcome.Cancelled
		4 => WaitOutcome.Taken
		_ => WaitOutcome.Fault
	}
}

fn fault_error(id Int) Error {
	report := msrt_promise_fault_report(id)
	return Error("fault: " + report, kind: "EIO", details: {"report": report})
}

fn outcome(id Int, how WaitOutcome) Error {
	return match how {
		TimedOut => Error("timed out", kind: "ETIMEDOUT")
		Cancelled => Error("cancelled", kind: "ECANCELED")
		Taken => Error("the result was already taken", kind: "EBADF")
		_ => fault_error(id)
	}
}

fn limit(id Int, options &PromiseOptions) Void {
	timeout := options.timeout
	if timeout != null { msrt_promise_limit(id, timeout.nanos.max(0)) }

	signal := options.cancel
	if signal != null {
		msrt_promise_on_cancel(id, signal.id)
	}
}

// Applies `options` to a promise in place, for an owner that keeps the promise (such
// as a server's accept loop). The timeout counts from now, and a provided cancel
// signal replaces the previous one. `with` is the chaining form.
export fn set_options[T](
	target &Promise[T], options &PromiseOptions = PromiseOptions()
) Void {
	limit(target.id, options)
}

fn taken_error(id Int) Error {
	cause := msrt_promise_take[Error](id)
	if cause != null { return cause }

	return outcome(id, WaitOutcome.Taken)
}

// The error of a `wait` whose runtime outcome is not success: the
// operation's own error for `OwnError`, otherwise the outcome's. One function for every
// failure keeps the error construction out of `wait`, whose frame stays on the stack
// while a task parks.
fn failure(id Int, how WaitOutcome) Error {
	if how == WaitOutcome.OwnError { return taken_error(id) }
	return outcome(id, how)
}

// Stores how the work ended (its result or error) in the promise `id`.
export fn complete[U](id Int, result U!) Void {
	if result.is_error() {
		msrt_promise_put(id, result.into_err(), 1)
		return
	}

	msrt_promise_put(id, result.get(), 0)
}

// Starts `entry` like a `Placement.Here` promise, except that when no other task is
// running it runs in the task that first waits on it, which saves the cost of a task
// of its own. Use it for operations that do not block for long, such as reading a
// file. The work follows the capture rules of `promise`.
export fn promise_when_idle[U](
	move entry fn() U!,
	site &String = caller_frame()
) Promise[U] {
	id := msrt_promise_spawn(id => complete(id, entry()), site, SPAWN_IDLE)
	return Promise[U](id: id)
}

// Returns where the call that omitted this argument is, as a fault report shows a
// frame: `file:line in function`. Use it only as a parameter default, in a function
// that is called directly; the compiler fills it in as a constant at each call.
export fn caller_frame() String {
	panic("caller_frame() is only valid as a parameter default")
}

// Runs `entry` as a promise and returns the promise. The closure follows the capture
// rules. A promise that is returned owns what `entry` captures and closes or drops it
// when its work ends (bind a `.clone()` first to keep a value). A promise that stays in
// the function reads its captures in place, so they must outlive it and cannot change
// while it lives; to give it a resource, move the resource into a helper that returns
// the promise. A fault
// inside ends only this promise, and `wait` reports it as `EIO`. `options.placement`
// picks the thread. `site` is the line a fault report gives after `task started by:`;
// leave it out and it is the line of this call. A helper that starts a promise for its
// caller takes `site: String = caller_frame()` itself and passes it on.
export fn promise[U](
	move entry fn() U!,
	options &PromiseOptions = PromiseOptions(),
	site &String = caller_frame()
) Promise[U] {
	how := match options.placement {
		Placement.Any => SPAWN_ANY
		Placement.Spread => SPAWN_SPREAD
		Placement.Here => SPAWN_HERE
	}

	id := msrt_promise_spawn(id => complete(id, entry()), site, how)
	limit(id, options)
	return Promise[U](id: id)
}

// Promises of this thread watched together; `next` reports which finished,
// each once.
opaque type WaitSet {
	// The runtime group.
	id Int
}

fn move WaitSet.close() Void! {
	msrt_group_free(self.id)
}

fn first_failure[T](
	set Int, pending &List[Promise[T]], slots &List[Slot[T]?], head UInt
) Error {
	while true {
		at := msrt_group_poll(set).to_uint64()
		if at == null { break }

		if slots[at] == null and at != head {
			result := pending[at].wait()
			if result.is_error() { return result.into_err() }
		}
	}

	return Error("cancelled", kind: "ECANCELED")
}

// The progress of `wait_all`: the promises, each one's result once taken (null until
// then), and where the in-order walk has reached.
type WaitAll[T] {
	pending List[Promise[T]]
	slots List[Slot[T]?] = []
	members List[Int] = []
	// The first promise not yet taken.
	head UInt = 0
	// Whether some promises could not join the set and are polled instead.
	partial Bool = false
	// The head a run was last tried for.
	tried UInt?
}

// Waits for the promise at `at` and keeps its result.
fn var WaitAll[T].take(at UInt) Void! {
	value := self.pending[at].wait()?
	self.slots[at] = Slot[T](value: value)
}

// Joins the remaining promises to the set (`partial` when one cannot join and is polled
// instead), then takes whichever finishes first.
fn var WaitAll[T].join_next(set Int) Void! {
	self.partial = msrt_group_join(set, self.members, self.head) != 1
	if self.partial { return ok(void) }

	next := msrt_group_next(set)
	if next == -2 { return error(Error("timed out", kind: "ETIMEDOUT")) }

	at := next.to_uint64()
	if at != null and self.slots[at] == null { self.take(at)? }
}

// Blocks until any remaining promise finishes, then takes every finished one.
fn var WaitAll[T].poll_rest() Void! {
	count := self.pending.length()
	ids := (self.head..count).filter(at => self.slots[at] == null).map(
		at => (self.pending[at].id)
	)
	if msrt_promise_wait_any(ids, -1) < 0 {
		return error(Error("timed out", kind: "ETIMEDOUT"))
	}

	for at in self.head..count {
		if self.slots[at] == null and self.pending[at].done() { self.take(at)? }
	}
}

// One step of the walk at `head`: take a finished promise, run one that has not
// started, or wait for the next to finish.
fn var WaitAll[T].step(set Int) Void! {
	head := self.head

	if self.slots[head] != null {
		self.head += 1
		return ok(void)
	}

	// Running an unstarted promise looks through the queue, so ask once per head: a
	// promise that was not there the first time never returns to it.
	fresh := self.tried != head
	self.tried = head

	ran := if fresh {
		promise_run_watched(self.pending[head].id, set, self.members, head)
	} else {
		WatchedRun.Pending
	}
	if ran == WatchedRun.Failed {
		return error(first_failure(set, self.pending, self.slots, head))
	}

	if ran != WatchedRun.Pending or (not fresh and self.pending[head].done()) {
		self.take(head)?
		self.head += 1
		return ok(void)
	}

	if not self.partial { return self.join_next(set) }

	return self.poll_rest()
}

// Waits for every promise and returns the results in order. The first promise to fail,
// in time rather than list order, ends the wait: the promises still running are
// cancelled and waited for before `wait_all` returns that error.
export fn wait_all[T](promises List[Promise[T]]) List[T]! {
	count := promises.length()
	var state = WaitAll[T](pending: promises)
	set := WaitSet(id: msrt_group_new())

	for at in 0..count {
		state.slots.append(null)
		state.members.append(state.pending[at].id)
	}

	// Go through the list in order and take what is finished. A promise that has not
	// started runs here. When it first waits, the rest join the set, so a failure
	// behind a slow promise ends that run and the wait without waiting for the slow
	// one. A run that never waits costs nothing for watching. When the next promise is
	// not finished, block until any promise finishes and take it. The set reports each
	// finished promise once.
	while state.head < count {
		state.step(set.id)?
	}

	var results List[T] = []

	for at in 0..count {
		slot := state.slots.pop()
		if slot != null { results.append(slot.value) }
	}

	results.reverse()
	return ok(results)
}

// Waits for the first promise to finish and returns its result; the others are
// cancelled and waited for. Errors are those of `wait`, and an empty list is an
// error.
export fn wait_first[T](promises List[Promise[T]]) T! {
	if promises.is_empty() {
		return error(Error("nothing to wait for", kind: "EINVAL"))
	}

	ids := promises.map(p => p.id)
	which := msrt_promise_wait_any(ids, -1)
	if which < 0 { return error(Error("timed out", kind: "ETIMEDOUT")) }

	return promises[which].wait()
}

// Returns a promise whose work runs in the task that first waits on it, on that task's
// stack, with no task of its own. The work may wait itself. `work` receives the new
// promise's id and must finish with `complete(id, ...)`. This is for stream
// implementations. Dropping the promise before any wait discards the work unrun.
export fn deferred[U](move work fn(Int) Void) Promise[U] {
	id := msrt_promise_defer(id => work(id))
	return Promise[U](id: id)
}

// Wraps the runtime promise `id`, which a native operation completes (a stream read
// or flush), as a `Promise`.
export fn adopt[U](id Int) Promise[U] {
	return Promise[U](id: id)
}

// A result held in a slot of its own so a `null` result can be told from an empty slot.
type Slot[T] {
	value T
}

SPAWN_ANY Int := 0
SPAWN_SPREAD Int := 1
SPAWN_HERE Int := 2
SPAWN_IDLE Int := 3

enum WatchedRun {
	Pending
	Ran
	Failed
	Finished
}

fn promise_run_watched(id, group Int, ids &List[Int], from UInt) WatchedRun {
	return match msrt_promise_run_watched(id, group, ids, from) {
		0 => WatchedRun.Pending
		1 => WatchedRun.Ran
		2 => WatchedRun.Failed
		_ => WatchedRun.Finished
	}
}
