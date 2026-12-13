import (
	Bytes from "@std/bytes.ms",
	bytes_ptr, list_ptr from "@std/c.ms",

	ms_fd_read_into, ms_fd_write_from, msrt_group_join, msrt_io_write_stdout_end,
	msrt_pipe_close, msrt_promise_run_watched, msrt_promise_wait_any,
	msrt_task_read_ctl from "@std/internal/abi/runtime.ms",
	msrt_bytes_buffer, msrt_list_into_bytes from "@std/internal/c/memory.ms",
)

// Runtime promise slots. Ids carry a generation: a stale
// id never matches. Outcome codes of msrt_promise_wait: 0 ok, 1 the operation's own
// error, 2 timed out, 3 cancelled, 4 closed (the result was already taken), 5 failed (a
// fault inside).

// A result held in a slot of its own: taking `Slot[T]` instead of `T` tells a result
// that is `null` (`T` nullable) from a result that is gone, which `T?` of a nullable
// `T` cannot. It has the layout of `T`.
export type Slot[T] {
	value T
}

export SPAWN_ANY Int := 0
export SPAWN_SPREAD Int := 1
export SPAWN_HERE Int := 2
export SPAWN_IDLE Int := 3

export fn pipe_close_writer(pipe Int) Void {
	msrt_pipe_close(pipe, false)
}

export fn pipe_close_reader(pipe Int) Void {
	msrt_pipe_close(pipe, true)
}

// What one read of a descriptor found: a chunk, the end, or nothing ready yet.
export enum ReadStep {
	Chunk(data Bytes)
	End
	NotReady
}

// One read step; `EIO` when the descriptor failed.
// ms: allow_effect ffi
export fn fd_read_step(fd Int, cap UInt, check_ready Bool) ReadStep! {
	room := if cap > 0 { cap } else { 65536 }
	var buf = msrt_bytes_buffer(room)
	result := ms_fd_read_into(fd, check_ready, list_ptr(buf), room)
	if result.is_error() {
		return error(Error(result.err().message.clone(), kind: "EIO"))
	}

	got := result.get()
	if got == null { return ok(ReadStep.End) }
	if got == 0 { return ok(ReadStep.NotReady) }

	buf.truncate(got)

	whole := msrt_list_into_bytes(buf)

	// A short read keeps no more memory than it uses.
	return ok(
		ReadStep.Chunk(
			if whole.length() < room / 2 { whole.clone() } else { whole }
		)
	)
}

// One write step: the byte count, or 0 when the descriptor is full; `EIO` on failure.
// ms: allow_effect ffi
export fn fd_write_step(fd Int, data &Bytes, start UInt) UInt! {
	result := ms_fd_write_from(fd, bytes_ptr(data), data.length(), start)
	if result.is_error() {
		return error(Error(result.err().message.clone(), kind: "EIO"))
	}

	return ok(result.get())
}

export TASK_READ_LIMIT Int := 0
export TASK_READ_LIMIT_RESTORE Int := 1
export TASK_READ_WHOLE Int := 2
export TASK_READS_WHOLE Int := 3

export fn msrt_task_reads_whole() Bool {
	return msrt_task_read_ctl(TASK_READS_WHOLE, 0) != 0
}

export fn msrt_io_write_stdout(text &String) Void {
	msrt_io_write_stdout_end(text, "")
}

// While held, bounds every wait of the running task: none lasts past `timeout_ns` in
// all, and one that reaches it reports a timeout to its caller. A bound already in
// force stays when it ends sooner. Dropping it puts the earlier bound back.
export type TaskReadLimit {
	previous Int
}

fn move TaskReadLimit.drop() Void {
	void msrt_task_read_ctl(TASK_READ_LIMIT_RESTORE, self.previous)
}

export fn task_read_limit(timeout_ns Int) TaskReadLimit {
	return TaskReadLimit(previous: msrt_task_read_ctl(TASK_READ_LIMIT, timeout_ns))
}

// While held, the running task reads a stream to its end, so a regular file may be read
// in one piece; otherwise a file comes in chunks. Dropping it puts the earlier setting
// back.
export type TaskReadsWhole {
	previous Int
}

fn move TaskReadsWhole.drop() Void {
	void msrt_task_read_ctl(TASK_READ_WHOLE, self.previous)
}

export fn task_reads_whole() TaskReadsWhole {
	return TaskReadsWhole(previous: msrt_task_read_ctl(TASK_READ_WHOLE, 1))
}

// How `promise_run_watched` ended.
export enum WatchedRun {
	Pending  // Nothing ran and the promise is still pending.
	Ran  // The promise ran.
	Failed  // A watched promise failed and ended the run.
	Finished  // The promise had already finished.
}

// Runs promise `id` on the waiter's own stack if no thread has taken it, watching the
// promises `ids` from index `from` on through `group`.
export fn promise_run_watched(id, group Int, ids &List[Int], from UInt) WatchedRun {
	return match msrt_promise_run_watched(id, group, ids, from) {
		0 => WatchedRun.Pending
		1 => WatchedRun.Ran
		2 => WatchedRun.Failed
		_ => WatchedRun.Finished
	}
}

// Adds the promises of `ids` from index `from` on to `group`. False when some belong to
// another thread and must be polled instead.
export fn group_join_all(group Int, ids &List[Int], from UInt) Bool {
	return msrt_group_join(group, ids, from) == 1
}

// The index of the first of `ids` to finish, waiting as long as it takes.
export fn promise_wait_any_untimed(ids &List[Int]) Int {
	return msrt_promise_wait_any(ids, -1)
}
