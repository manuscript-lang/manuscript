// ms: allow_effect ffi

// Internal capability-backed OS descriptor streams for `@std/os/process.ms`
// (`Subprocess` pipes), keeping `Subprocess.{stdin,stdout,stderr}` pure (gated at
// `spawn`) while public
// `DescriptorSource` and `DescriptorSink` in `@std/io/io.ms` require `ffi`.
import (
	Bytes, BytesBuilder from "@std/bytes.ms",
	ReadStream, WriteStream from "@std/io/io.ms",

	msrt_fd_close, msrt_fd_prep from "@std/internal/abi/runtime.ms",
	DEFAULT_CHUNK_BYTES, FdReadStep, HIGH_WATER, fd_read_cap, fd_read_step,
	fd_remaining, fd_wait, fd_write_step from "@std/internal/io/fd.ms",
)

fn prepare_raw_source(var s &RawDescriptorSource) Void {
	if s.prepared or s.id < 0 { return }

	s.prepared = true

	var left UInt = 0
	flags := 1 | (if s.nonblock { 8 } else { 0 })
	mask := msrt_fd_prep(s.id, flags, left)
	s.nonblock = (mask & 1) != 0
	s.regular = (mask & 2) != 0
	s.file_left = left
}

fn raw_read_step(s &RawDescriptorSource) FdReadStep! {
	check_ready := not s.regular and not s.nonblock
	return fd_read_step(s.id, fd_read_cap(s.file_left), check_ready)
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

	prepare_raw_source(self)

	while true {
		match raw_read_step(self)? {
			Chunk(chunk) => {
				self.file_left = fd_remaining(self.file_left, chunk.length())
				return ok(chunk)
			}
			End => return ok(null)
			NotReady => {
				if fd_wait(self.id, 1)? == 0 { return ok(null) }
			}
		}
	}
}

fn move RawDescriptorSource.close() Void! {
	if self.closed { return ok() }

	self.closed = true
	if self.owns and self.id >= 0 { msrt_fd_close(self.id) }
}

fn prepare_raw_sink(var s &RawDescriptorSink) Void {
	if s.prepared or s.id < 0 { return }

	s.prepared = true

	var left UInt = 0
	flags := 2 | (if s.nonblock { 8 } else { 0 })
	mask := msrt_fd_prep(s.id, flags, left)
	s.nonblock = (mask & 1) != 0
}

fn drain_raw_sink(var s &RawDescriptorSink) Bool {
	while s.out_start < s.out.length() {
		step := fd_write_step(s.id, s.out.view(0, s.out.length()), s.out_start)

		if step.is_error() {
			s.err = step.err().message.clone()
			s.out.clear()
			s.out_start = 0
			return true
		}

		written := step.get()
		if written == 0 { return false }

		s.out_start += written
	}

	s.out.clear()
	s.out_start = 0
	return true
}

fn check_raw_sink_error(s &RawDescriptorSink) Void! {
	if not s.err.is_empty() { return error(Error(s.err.clone(), kind: "EIO")) }
}

fn flush_raw_sink(var s &RawDescriptorSink) Void! {
	if s.id < 0 { return ok() }

	check_raw_sink_error(s)?

	while s.out_start < s.out.length() {
		if drain_raw_sink(s) { break }
		if fd_wait(s.id, 2)? == 0 { break }
	}

	return check_raw_sink_error(s)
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

	check_raw_sink_error(self)?
	prepare_raw_sink(self)

	if self.out_start >= DEFAULT_CHUNK_BYTES {
		rem := self.out.view(self.out_start, self.out.length()).clone()
		self.out.clear()
		self.out.append_bytes(rem)
		self.out_start = 0
	}

	self.out.append_bytes(value)
	if self.out.length() - self.out_start >= DEFAULT_CHUNK_BYTES {
		void drain_raw_sink(self)
	}
	check_raw_sink_error(self)?
	if self.out.length() - self.out_start > HIGH_WATER {
		return flush_raw_sink(self)
	}
}

fn var RawDescriptorSink.flush() Void! {
	if self.closed { return ok() }
	return flush_raw_sink(self)
}

fn move RawDescriptorSink.close() Void! {
	if self.closed { return ok() }

	self.closed = true

	drained := flush_raw_sink(self)
	if self.owns and self.id >= 0 { msrt_fd_close(self.id) }
	self.out.clear()
	self.out_start = 0
	return drained
}

export fn descriptor_read_stream(id Int) ReadStream[Bytes] {
	return ReadStream[Bytes](RawDescriptorSource(id))
}

export fn descriptor_write_stream(id Int) WriteStream[Bytes] {
	return WriteStream[Bytes](RawDescriptorSink(id))
}
