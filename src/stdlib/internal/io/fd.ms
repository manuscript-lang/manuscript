// ms: allow_effect ffi

// Shared OS file-descriptor read/write step helpers used by `@std/io/io.ms` and
// `@std/internal/io/descriptor.ms`.
import (
	Bytes from "@std/bytes.ms",

	ms_fd_read, ms_fd_write, msrt_fd_wait,
	msrt_task_read_ctl from "@std/internal/abi/runtime.ms",
)

export DEFAULT_CHUNK_BYTES UInt := 65536
export HIGH_WATER UInt := 1048576
MAX_WHOLE_READ_BYTES UInt := 67108864

export enum FdReadStep {
	Chunk(data Bytes)
	End
	NotReady
}

fn io_error(err Error) Error {
	return Error(err.message.clone(), kind: "EIO")
}

// Waits for the descriptor to be ready for `events` (1 read, 2 write) and returns the
// ready bits, 0 when the wait ended without any. `ETIMEDOUT` when a deadline ran out,
// `ECANCELED` when the task was cancelled.
export fn fd_wait(id, events Int) Int! {
	waited := msrt_fd_wait(id, events)
	if waited == -1 { return error(Error("timed out", kind: "ETIMEDOUT")) }
	if waited == -2 { return error(Error("cancelled", kind: "ECANCELED")) }

	return ok(waited)
}

export fn fd_read_step(fd Int, cap UInt, check_ready Bool) FdReadStep! {
	room := if cap > 0 { cap } else { DEFAULT_CHUNK_BYTES }
	got := ms_fd_read(fd, check_ready, room).map_error(io_error)?
	if got == null { return ok(FdReadStep.End) }
	if got.is_empty() { return ok(FdReadStep.NotReady) }

	return ok(FdReadStep.Chunk(got))
}

export fn fd_write_step(fd Int, data &Bytes, start UInt) UInt! {
	return ms_fd_write(fd, data, start).map_error(io_error)
}

export fn fd_read_cap(file_left UInt) UInt {
	if file_left <= DEFAULT_CHUNK_BYTES or msrt_task_read_ctl(3, 0) == 0 {
		return DEFAULT_CHUNK_BYTES
	}
	return file_left.min(MAX_WHOLE_READ_BYTES)
}

export fn fd_remaining(left, got UInt) UInt {
	if got < left { return left - got }
	return 0
}
