import (
	Bytes from "@std/bytes.ms",
	ConstPtr, Ptr, bytes_ptr, list_ptr from "@std/c.ms",

	msrt_bytes_buffer, msrt_list_into_bytes from "@std/internal/c/bytes.ms",
)

// Runtime promise slots. Ids carry a generation: a stale
// id never matches. Outcome codes of msrt_promise_wait: 0 ok, 1 the operation's own
// error, 2 timed out, 3 cancelled, 4 closed (the result was already taken), 5 failed (a
// fault inside).

export extern fn msrt_promise_put[T](id Int, move value T, failed Int) Void

export extern fn msrt_promise_take[T](id Int) T?

// A result held in a slot of its own: taking `Slot[T]` instead of `T` tells a result
// that is `null` (`T` nullable) from a result that is gone, which `T?` of a nullable
// `T` cannot. It has the layout of `T`.
export type Slot[T] {
	value T
}

// Waits for the promise without a limit and takes its value. `null` when it ended any
// other way; `msrt_promise_wait` then says which.
export extern fn msrt_promise_result[T](id Int) T?

export extern fn msrt_promise_done(id Int) Bool

// Starts `work` as a new promise and returns its id. The work is called with that id
// and finishes with `msrt_promise_put`. `site` is the line a fault report names as the
// start. `how` picks the thread: SPAWN_ANY queues the work on the calling thread, where
// its waiter runs it or an idle thread takes it; SPAWN_SPREAD uses the least loaded
// thread; SPAWN_HERE is always a task on the calling thread; SPAWN_IDLE is SPAWN_HERE,
// except that with no other task running the work waits for its waiter.
export extern fn msrt_promise_spawn(work fn(Int) Void, site String, how Int) Int

export SPAWN_ANY Int := 0
export SPAWN_SPREAD Int := 1
export SPAWN_HERE Int := 2
export SPAWN_IDLE Int := 3

export extern fn msrt_promise_wait(id, timeout_ns Int) Int

// Limits the promise: once `timeout_ns` has passed from now without a result it is
// cancelled and a wait reports a timeout.
export extern fn msrt_promise_limit(id, timeout_ns Int) Void

// Cancels the promise if it has not finished; a wait then reports a cancellation. It
// does not wait.
export extern fn msrt_promise_cancel(id Int) Void

// Makes the promise listen to the cancel switch: when it fires the promise is
// cancelled. Call it once the work has started.
export extern fn msrt_promise_on_cancel(id, cancel Int) Void

// A new cancel switch that has not fired, as an id.
export extern fn msrt_cancel_new() Int

// Fires the switch: every promise listening to it is cancelled. Firing twice does
// nothing.
export extern fn msrt_cancel_fire(id Int) Void

// Whether the switch has fired; a freed switch reads as not fired.
export extern fn msrt_cancel_fired(id Int) Bool

// Frees the switch; the promises that listened keep running.
export extern fn msrt_cancel_free(id Int) Void

// The index of the first of `ids` to finish, waiting up to `timeout_ns` (negative: no
// limit); -1 on timeout.
export extern fn msrt_promise_wait_any(ids List[Int], timeout_ns Int) Int

// A wait group watches promises of this thread and reports each as it finishes, so
// waiting for many costs one step per promise instead of a rescan after every wake.
// `add` answers false when the promise cannot join (it lives on another thread); `next`
// waits for a finished promise and answers the tag it was added with, or -1 when none
// is left.
export extern fn msrt_group_new() Int

export extern fn msrt_group_next(group Int) Int

// Runs promise `id` on the waiter's own stack if no thread has taken it. The waiter's
// promises have the ids `ids`: while the promise runs, one of them that fails ends the
// run at its next wait (the run ends as cancelled), and those from index `from` on join
// `group` when the run first waits. Answers 0 when nothing ran and `id` is still
// pending, 1 when a promise ran, 2 when a failure ended the run, 3 when `id` is
// already finished.
export extern fn msrt_promise_run_watched(id, group Int, ids List[Int], from UInt) Int

// Adds the promises of `ids` from index `from` on to `group`, tagged by index, unless
// that was done; answers 1 when all joined, 2 when some belong to another thread.
export extern fn msrt_group_join(group Int, ids List[Int], from UInt) Int

// The tag of a finished promise not reported yet, or -1; never waits.
export extern fn msrt_group_poll(group Int) Int

export extern fn msrt_group_free(group Int) Void

export extern fn msrt_promise_fault_report(id Int) String

export extern fn msrt_promise_drop(id Int) Void

// Cancels and joins the work of `id`, then drops it unless a result is left for the
// caller to take (true): the caller takes it and calls `msrt_promise_drop`.
export extern fn msrt_promise_close(id Int) Bool

// A promise that finishes after `ns` nanoseconds; it has no task. Wait with code 0.
export extern fn msrt_promise_sleep(ns Int) Int

// In-memory pipes. A pipe starts with one writer, the Pipe
// value itself.
export extern fn msrt_pipe_new(capacity UInt) Int

// Another writing end.
export extern fn msrt_pipe_add_writer(pipe Int) Void

// Moves a value in; 0 written, 1 the reader is gone (the value is dropped). Never
// waits.
export extern fn msrt_pipe_write[T](pipe Int, move value T) Int

// A promise for the next value (take it with msrt_promise_take[T]); finishes with no
// value at the end.
export extern fn msrt_pipe_read(pipe Int) Int

// The next queued value without a promise; none when nothing is queued right now.
export extern fn msrt_pipe_try[T](pipe Int) T?

// 1 when a read would end with no value: every writer closed and nothing is queued.
export extern fn msrt_pipe_ended(pipe Int) Int

export extern fn msrt_pipe_brief_wait(pipe Int) Int

// A promise that finishes when no more than `capacity` values are queued, or the reader
// is gone.
export extern fn msrt_pipe_flush(pipe Int) Int

// Drops one writer of the pipe (`reader` false) or the reader itself (`reader` true).
extern fn msrt_pipe_close(pipe Int, reader Bool) Void

export fn pipe_close_writer(pipe Int) Void {
	msrt_pipe_close(pipe, false)
}

export fn pipe_close_reader(pipe Int) Void {
	msrt_pipe_close(pipe, true)
}

// Raw descriptor wait + step primitives backing DescriptorSource and DescriptorSink in
// @std/io/io.ms. `msrt_fd_wait` parks the task until `fd` is ready for `events` (1
// read, 2 write) and returns the ready bits; 0 when the descriptor cannot be watched,
// -1 when a read limit or deadline passed, -2 when the task was cancelled.
export extern fn msrt_fd_wait(fd, events Int) Int

export extern fn msrt_fd_prep(fd, flags Int, var file_left &UInt) Int

// A plain C ABI read into `dst`: `null` at the end, 0 when the descriptor is not ready,
// else the byte count.
extern fn ms_fd_read_into(fd Int, check_ready Bool, dst Ptr[UInt8], cap UInt) UInt?!

// Writes `data` from `start`: the byte count, 0 when the descriptor is full.
extern fn ms_fd_write_from(fd Int, src ConstPtr[UInt8], length, start UInt) UInt!

// One read step: 0 and `out` set with a chunk, 1 at the end, 2 when not ready, 3 and
// `err` set on failure.
// ms: allow_effect ffi
export fn fd_read_step(
	fd Int, cap UInt, check_ready Bool, var out &Bytes, var err &String
) Int {
	room := if cap > 0 { cap } else { 65536 }
	var buf = msrt_bytes_buffer(room)
	result := ms_fd_read_into(fd, check_ready, list_ptr(buf), room)

	if result.is_error() {
		err = result.err().message.clone()
		return 3
	}

	got := result.get()
	if got == null { return 1 }
	if got == 0 { return 2 }

	buf.truncate(got)

	whole := msrt_list_into_bytes(buf)

	// A short read keeps no more memory than it uses.
	out = if whole.length() < room / 2 { whole.clone() } else { whole }
	return 0
}

// One write step: the byte count, 0 when the descriptor is full, -1 and `err` set on
// failure.
// ms: allow_effect ffi
export fn fd_write_step(fd Int, data &Bytes, start UInt, var err &String) Int {
	result := ms_fd_write_from(fd, bytes_ptr(data), data.length(), start)

	if result.is_error() {
		err = result.err().message.clone()
		return -1
	}

	return result.get().to_int() or 0
}

export extern fn msrt_fd_close(fd Int) Void

// The running task's read settings: `which` is TASK_READ_LIMIT (sets the limit, returns
// the previous one), TASK_READ_LIMIT_RESTORE, TASK_READ_WHOLE (sets, returns the
// previous setting) or TASK_READS_WHOLE (asks).
extern fn msrt_task_read_ctl(which, value Int) Int

export TASK_READ_LIMIT Int := 0
export TASK_READ_LIMIT_RESTORE Int := 1
export TASK_READ_WHOLE Int := 2
export TASK_READS_WHOLE Int := 3

export fn msrt_task_reads_whole() Bool {
	return msrt_task_read_ctl(TASK_READS_WHOLE, 0) != 0
}

// A new promise whose work runs in the first task that waits on it, called with the
// promise's id.
export extern fn msrt_promise_defer(work fn(Int) Void) Int

// The process-wide output buffers; standard output is flushed
// at exit.
extern fn msrt_io_write_stdout_end(text, end String) Void

export fn msrt_io_write_stdout(text &String) Void {
	msrt_io_write_stdout_end(text, "")
}

export extern fn msrt_io_write_stderr(text String) Void

export extern fn msrt_io_write_bytes_stdout(data Bytes) Void

export extern fn msrt_io_write_bytes_stderr(data Bytes) Void

// Bounds every wait of the running task until it is restored: none lasts past
// `timeout_ns` in all, and one that reaches it reports a timeout to its caller. A bound
// already in force stays when it ends sooner. Returns the previous limit.
export fn msrt_task_read_limit(timeout_ns Int) Int {
	return msrt_task_read_ctl(TASK_READ_LIMIT, timeout_ns)
}

// Tells the runtime whether the running task reads a stream to its end (1), so a
// regular file may be read in one piece; otherwise a file comes in chunks. Returns the
// previous setting.
export fn msrt_task_read_whole(on Int) Int {
	return msrt_task_read_ctl(TASK_READ_WHOLE, on)
}

// Puts back the limit `msrt_task_read_limit` returned.
export fn msrt_task_read_limit_restore(previous Int) Void {
	void msrt_task_read_ctl(TASK_READ_LIMIT_RESTORE, previous)
}
