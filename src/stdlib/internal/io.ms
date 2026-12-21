// ms: allow_effect ffi

// Shared OS file-descriptor stream implementation used by public `DescriptorSource` /
// `DescriptorSink` in `@std/io/io.ms` (which require `ffi`) and capability-backed
// `Subprocess` pipes in `@std/os/process.ms` (gated at `spawn`).
import (
	Bytes, BytesBuilder from "@std/bytes.ms",
	ReadStream, WriteStream from "@std/io/io.ms",

	ms_fd_read, ms_fd_write, msrt_fd_close, msrt_fd_prep, msrt_fd_wait,
	msrt_task_read_ctl from "@std/internal/abi/runtime.ms",
)

DEFAULT_CHUNK_BYTES UInt := 65536
HIGH_WATER UInt := 1048576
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
fn fd_wait(id, events Int) Int! {
	waited := msrt_fd_wait(id, events)
	if waited == -1 { return error(Error("timed out", kind: "ETIMEDOUT")) }
	if waited == -2 { return error(Error("cancelled", kind: "ECANCELED")) }

	return ok(waited)
}

fn fd_read_cap(file_left UInt) UInt {
	if file_left <= DEFAULT_CHUNK_BYTES or msrt_task_read_ctl(3, 0) == 0 {
		return DEFAULT_CHUNK_BYTES
	}
	return file_left.min(MAX_WHOLE_READ_BYTES)
}

fn fd_remaining(left, got UInt) UInt {
	if got < left { return left - got }
	return 0
}

export fn fd_source_prep(
	id Int, var nonblock, prepared, regular &Bool, var file_left &UInt
) Void {
	if prepared or id < 0 { return }

	prepared = true

	var left UInt = 0
	flags := 1 | (if nonblock { 8 } else { 0 })
	mask := msrt_fd_prep(id, flags, left)
	nonblock = (mask & 1) != 0
	regular = (mask & 2) != 0
	file_left = left
}

export fn fd_source_read_step(
	id Int, nonblock, regular Bool, file_left UInt
) FdReadStep! {
	check_ready := not regular and not nonblock
	cap := fd_read_cap(file_left)
	room := if cap > 0 { cap } else { DEFAULT_CHUNK_BYTES }
	got := ms_fd_read(id, check_ready, room).map_error(io_error)?
	if got == null { return ok(FdReadStep.End) }
	if got.is_empty() { return ok(FdReadStep.NotReady) }

	return ok(FdReadStep.Chunk(got))
}

export fn fd_source_next(id Int, nonblock, regular Bool, var file_left &UInt) Bytes?! {
	while true {
		match fd_source_read_step(id, nonblock, regular, file_left)? {
			Chunk(chunk) => {
				file_left = fd_remaining(file_left, chunk.length())
				return ok(chunk)
			}
			End => return ok(null)
			NotReady => {
				if fd_wait(id, 1)? == 0 { return ok(null) }
			}
		}
	}
}

export fn fd_source_close(id Int, owns Bool, var closed &Bool) Void! {
	if closed { return ok() }

	closed = true
	if owns and id >= 0 { msrt_fd_close(id) }
}

fn fd_drain_sink(
	id Int, var out &BytesBuilder, var out_start &UInt, var err &String
) Bool {
	while out_start < out.length() {
		step := ms_fd_write(id, out.view(0, out.length()), out_start).map_error(
			io_error
		)

		if step.is_error() {
			err = step.err().message.clone()
			out.clear()
			out_start = 0
			return true
		}

		written := step.get()
		if written == 0 { return false }

		out_start += written
	}

	out.clear()
	out_start = 0
	return true
}

fn fd_check_sink_error(err &String) Void! {
	if not err.is_empty() { return error(Error(err.clone(), kind: "EIO")) }
}

export fn fd_sink_prep(id Int, var nonblock, prepared &Bool) Void {
	if prepared or id < 0 { return }

	prepared = true

	var left UInt = 0
	flags := 2 | (if nonblock { 8 } else { 0 })
	mask := msrt_fd_prep(id, flags, left)
	nonblock = (mask & 1) != 0
}

export fn fd_sink_flush(
	id Int, var out &BytesBuilder, var out_start &UInt, var err &String
) Void! {
	if id < 0 { return ok() }

	fd_check_sink_error(err)?

	while out_start < out.length() {
		if fd_drain_sink(id, out, out_start, err) { break }
		if fd_wait(id, 2)? == 0 { break }
	}

	return fd_check_sink_error(err)
}

export fn fd_sink_write(
	id Int, var out &BytesBuilder, var out_start &UInt, var err &String, value &Bytes
) Void! {
	fd_check_sink_error(err)?

	if out_start >= DEFAULT_CHUNK_BYTES {
		rem := out.view(out_start, out.length()).clone()
		out.clear()
		out.append_bytes(rem)
		out_start = 0
	}

	out.append_bytes(value)
	if out.length() - out_start >= DEFAULT_CHUNK_BYTES {
		void fd_drain_sink(id, out, out_start, err)
	}
	fd_check_sink_error(err)?
	if out.length() - out_start > HIGH_WATER {
		return fd_sink_flush(id, out, out_start, err)
	}
}

export fn fd_sink_close(
	id Int, owns Bool, var out &BytesBuilder, var out_start &UInt, var err &String
) Void! {
	drained := fd_sink_flush(id, out, out_start, err)
	if owns and id >= 0 { msrt_fd_close(id) }
	out.clear()
	out_start = 0
	return drained
}

type RawDescriptorSource {
	id Int
	closed Bool = false
	owns, nonblock Bool = true
	prepared, regular Bool = false
	file_left UInt = 0
}

fn var RawDescriptorSource.next() Bytes?! {
	if self.closed or self.id < 0 { return ok(null) }

	fd_source_prep(self.id, self.nonblock, self.prepared, self.regular, self.file_left)
	return fd_source_next(self.id, self.nonblock, self.regular, self.file_left)
}

fn move RawDescriptorSource.close() Void! {
	return fd_source_close(self.id, self.owns, self.closed)
}

type RawDescriptorSink {
	id Int
	closed Bool = false
	owns, nonblock Bool = true
	prepared Bool = false
	out BytesBuilder = BytesBuilder()
	out_start UInt = 0
	err String = ""
}

fn var RawDescriptorSink.write(value Bytes) Void! {
	if self.closed or self.id < 0 {
		return error(Error("stream: closed", kind: "EBADF"))
	}

	fd_sink_prep(self.id, self.nonblock, self.prepared)
	return fd_sink_write(self.id, self.out, self.out_start, self.err, value)
}

fn var RawDescriptorSink.flush() Void! {
	if self.closed { return ok() }
	return fd_sink_flush(self.id, self.out, self.out_start, self.err)
}

fn move RawDescriptorSink.close() Void! {
	if self.closed { return ok() }

	self.closed = true
	return fd_sink_close(self.id, self.owns, self.out, self.out_start, self.err)
}

export fn descriptor_read_stream(id Int) ReadStream[Bytes] {
	return ReadStream[Bytes](RawDescriptorSource(id))
}

export fn descriptor_write_stream(id Int) WriteStream[Bytes] {
	return WriteStream[Bytes](RawDescriptorSink(id))
}
