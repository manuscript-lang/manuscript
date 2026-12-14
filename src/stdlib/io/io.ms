// ms: allow_effect ffi
// ms: allow_effect std.clock.read

import (
	Bytes, BytesBuilder from "@std/bytes.ms",
	bytes_ptr, list_ptr from "@std/c.ms",
	Duration, monotonic from "@std/time.ms",

	ms_fd_read_into, ms_fd_write_from, msrt_fd_close, msrt_fd_prep, msrt_fd_wait,
	msrt_io_write_bytes_stderr, msrt_io_write_stderr, msrt_task_read_ctl,
	msstd_io_flush_stdout, msstd_io_redirect_null, msstd_io_write_bytes_stdout,
	msstd_io_write_stdout from "@std/internal/abi/runtime.ms",
	msrt_bytes_buffer, msrt_list_into_bytes from "@std/internal/c/memory.ms",
	resource_closed from "@std/internal/runtime/errors.ms",
	PipeHandle, pipe_add_reader, pipe_add_writer, pipe_flush, pipe_new, pipe_next,
	pipe_release, pipe_write from "@std/internal/runtime/pipe.ms",
)

// ---- Streams ------------------------------------------------------------------------------------------------------

// Supplies the items of a stream; `next` may wait for an item to become available.
export interface Source[T] {
	// Returns the next item, waiting when needed. Returns `null` at the end of the
	// stream and an error when the source fails.
	var fn next() T?!
	// Releases what the source owns; the stream calls it once, when it closes.
	move fn close() Void!
}

// Receives written values and defines their buffering, when they count as flushed
// and how the sink is cleaned up.
export interface Sink[T] {
	// Accepts `value` and returns any write failure. Waits while the sink is full, so a
	// writer cannot outrun it.
	var fn write(value T) Void!
	// Returns once everything written has drained. A descriptor sink drains its pending
	// bytes; a pipe waits until its queue is at most its capacity or its reader closes.
	var fn flush() Void!
	// Called when the stream closes, to release what the sink owns. The sink decides
	// how buffered work finishes, and may wait.
	move fn close() Void!
}

// A stream of items. `for item in stream:` walks it, and a failed read returns its
// error from the enclosing function, as `?` would. `next` waits inside the source, so
// a task parks only at a file, socket or pipe. Make one with `ReadStream(source)`.
// The stream owns its source; closing or dropping the stream releases the source and
// what it owns.
export type ReadStream[T] {
	// The source this stream pulls; `close` replaces it with an ended one so what it
	// owned is released at once.
	source Source[T]
	// Whether `close` has run; a closed stream is at its end.
	closed Bool = false
}

// Returns the next item, or `null` at the end or after `close`. A failed read returns
// its error. With `timeout`, a read that waits that long in total (a stalled socket)
// fails with `ETIMEDOUT`. The source may be left mid-item, so close the stream
// afterwards.
fn var ReadStream[T].next(timeout &Duration?) T?! {
	if self.closed { return ok(null) }

	bound := timeout
	if bound != null { return read_bounded(self.source, bound) }

	return self.source.next()
}

// Closes the source and drops it, so a socket or file it held is released now.
// Later calls do nothing.
fn move ReadStream[T].close() Void! {
	if self.closed { return ok() }

	self.closed = true
	return self.source.close()
}

// Half-closes the stream: closes the source now and leaves the stream ended, so a
// holder (a connection's input side) keeps its other parts. Later reads return `null`.
fn var ReadStream[T].end() Void! {
	self.closed = true

	source := self.source
	self.source = EndedSource[T]()
	return source.close()
}

// The next item, with every wait of the task bounded by `nanos`.
fn next_within[T](var source &Source[T], nanos Int) T?! {
	held := task_read_limit(nanos)
	return source.next()
}

fn read_bounded[T](var source &Source[T], bound &Duration) T?! {
	var nanos = bound.nanos
	if nanos < 0 { nanos = 0 }

	started := monotonic()
	got := next_within(source, nanos)
	if got.is_error() and monotonic().difference(started).compare(bound) >= 0 {
		return error(Error("read timed out", kind: "ETIMEDOUT"))
	}

	return got
}

// A source with nothing left: the one a closed `ReadStream` holds.
type EndedSource[T] { }

fn var EndedSource[T].next() T?! {
	return ok(null)
}

fn move EndedSource[T].close() Void! {
	return ok()
}

// A stream that sends values out with `write`; `flush` waits until the destination
// has taken them. Make one with `WriteStream(sink)`. The stream owns its sink and
// closes it when its scope ends.
export type WriteStream[T] {
	// The destination the stream's writes go to; `close` replaces it with a closed one.
	sink Sink[T]
}

// Sends `value` to the sink, which may wait; returns sink errors, including `EBADF`
// for a closed pipe reader.
fn var WriteStream[T].write(value T) Void! {
	return self.sink.write(value)
}

// Returns once the sink has drained what was written; a pipe may still hold up to
// its capacity of unread values.
fn var WriteStream[T].flush() Void! {
	return self.sink.flush()
}

// Closes the sink and drops it. A custom sink may wait while closing.
fn move WriteStream[T].close() Void! {
	return self.sink.close()
}

// Half-closes the stream: closes the sink now and leaves the stream refusing writes, so
// the holder (a connection's output side) keeps its other parts.
fn var WriteStream[T].end() Void! {
	sink := self.sink
	self.sink = ClosedSink[T]()
	return sink.close()
}

// A sink that refuses every write: the one a closed `WriteStream` holds.
type ClosedSink[T] { }

fn var ClosedSink[T].write(value T) Void! {
	return error(resource_closed())
}

fn var ClosedSink[T].flush() Void! {
	return ok()
}

fn move ClosedSink[T].close() Void! {
	return ok()
}

// ---- Descriptors and standard input --------------------------------------------------------------------------------

// Waits for the descriptor to be ready for `events` (1 read, 2 write) and returns the
// ready bits, 0 when the wait ended without any. `ETIMEDOUT` when a deadline ran out,
// `ECANCELED` when the task was cancelled.
fn wait_fd(id, events Int) Int! {
	waited := msrt_fd_wait(id, events)
	if waited == -1 { return error(Error("timed out", kind: "ETIMEDOUT")) }
	if waited == -2 { return error(Error("cancelled", kind: "ECANCELED")) }

	return ok(waited)
}

fn prepare_source(var s &DescriptorSource) Void {
	if s.prepared or s.id < 0 { return }

	s.prepared = true

	var left UInt = 0
	flags := 1 | (if s.nonblock { 8 } else { 0 })
	mask := msrt_fd_prep(s.id, flags, left)
	s.nonblock = (mask & 1) != 0
	s.regular = (mask & 2) != 0
	s.file_left = left
}

// What is left of a file of `left` bytes after reading `got`.
fn remaining(left, got UInt) UInt {
	if got < left { return left - got }
	return 0
}

// The bytes to ask for in one read: a whole file at once (up to 64 MiB) when the task
// may read it whole, else 64 KiB.
fn read_cap(file_left UInt) UInt {
	if file_left <= 65536 or msrt_task_read_ctl(3, 0) == 0 { return 65536 }
	if file_left < 67108864 { return file_left }

	return 67108864
}

// Reads chunks from the runtime descriptor `id` (a pipe, socket or file)
// until the end; a negative id is already at its end. Wrap it as
// `ReadStream(DescriptorSource(id))` to get a stream.
export type DescriptorSource {
	// The OS file descriptor read from.
	id Int
	// Set by `close`, so a second close (the owner's scope end) releases nothing.
	closed Bool = false
	// Whether closing this source closes the underlying OS file descriptor.
	owns Bool = true
	// Whether non-blocking mode is requested/enabled on `id`.
	nonblock Bool = true
	// Whether `fstat` and non-blocking setup have run on `id`.
	prepared Bool = false
	// Whether `id` refers to a regular file (never poll-registered).
	regular Bool = false
	// Estimated unread bytes remaining when `regular` is true.
	file_left UInt = 0
}

// One read of the descriptor: a chunk, the end, or nothing ready yet; `EIO` on failure.
fn DescriptorSource.read_step() ReadStep! {
	check_ready := not self.regular and not self.nonblock
	return fd_read_step(self.id, read_cap(self.file_left), check_ready)
}

// Waits for the next chunk of the descriptor. Returns `null` at its end and `EIO`
// when the descriptor failed. A wait that ends early, such as at the `timeout` of
// `ReadStream.next`, returns `ETIMEDOUT`.
fn var DescriptorSource.next() Bytes?! {
	if self.closed or self.id < 0 { return ok(null) }

	prepare_source(self)

	while true {
		match self.read_step()? {
			Chunk(chunk) => {
				self.file_left = remaining(self.file_left, chunk.length())
				return ok(chunk)
			}
			End => return ok(null)
			NotReady => {
				if wait_fd(self.id, 1)? == 0 { return ok(null) }
			}
		}
	}
}

// Releases the descriptor without waiting.
fn move DescriptorSource.close() Void! {
	if self.closed { return ok() }

	self.closed = true
	if self.owns and self.id >= 0 { msrt_fd_close(self.id) }
}

// Bytes a descriptor may hold queued before `write` waits for it to drain.
HIGH_WATER UInt := 1048576

fn prepare_sink(var s &DescriptorSink) Void {
	if s.prepared or s.id < 0 { return }

	s.prepared = true

	var left UInt = 0
	flags := 2 | (if s.nonblock { 8 } else { 0 })
	mask := msrt_fd_prep(s.id, flags, left)
	s.nonblock = (mask & 1) != 0
}

fn drain_sink_now(var s &DescriptorSink) Bool {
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

fn flush_sink_pending(var s &DescriptorSink) Void! {
	if s.id < 0 { return ok() }
	if not s.err.is_empty() { return error(Error(s.err.clone(), kind: "EIO")) }

	while s.out_start < s.out.length() {
		if drain_sink_now(s) { break }
		if wait_fd(s.id, 2)? == 0 { break }
	}

	if not s.err.is_empty() { return error(Error(s.err.clone(), kind: "EIO")) }
}

// Writes to the runtime descriptor `id`; a negative id fails every write
// with `EBADF`. Wrap it as `WriteStream(DescriptorSink(id))` to get a stream.
export type DescriptorSink {
	// The OS file descriptor written to.
	id Int
	// Set by `close`, so a second close (the owner's scope end) releases nothing.
	closed Bool = false
	// Whether closing this sink closes the underlying OS file descriptor.
	owns Bool = true
	// Whether non-blocking mode is requested/enabled on `id`.
	nonblock Bool = true
	// Whether non-blocking setup has run on `id`.
	prepared Bool = false
	// Queued bytes awaiting OS writes.
	out BytesBuilder = BytesBuilder()
	// Byte offset in `out` of the first unwritten byte.
	out_start UInt = 0
	// Terminal OS write error message, if any.
	err String = ""
}

// Queues the bytes for the descriptor; returns `EBADF` once it is closed. A write
// that leaves more than `HIGH_WATER` bytes queued waits until the descriptor has taken
// them, so a slow reader slows the writer. An OS write failure returns `EIO`, and
// later writes and flushes keep returning it until the descriptor closes.
fn var DescriptorSink.write(value Bytes) Void! {
	if self.closed or self.id < 0 {
		return error(Error("stream: closed", kind: "EBADF"))
	}
	if not self.err.is_empty() { return error(Error(self.err.clone(), kind: "EIO")) }

	prepare_sink(self)

	if self.out_start >= 65536 {
		rem := self.out.view(self.out_start, self.out.length()).clone()
		self.out.clear()
		self.out.append_bytes(rem)
		self.out_start = 0
	}

	self.out.append_bytes(value)
	if self.out.length() - self.out_start >= 65536 { void drain_sink_now(self) }
	if not self.err.is_empty() { return error(Error(self.err.clone(), kind: "EIO")) }
	if self.out.length() - self.out_start > HIGH_WATER {
		return flush_sink_pending(self)
	}
}

// Waits until the queued bytes have been handed to the descriptor; an OS write
// failure returns `EIO`.
fn var DescriptorSink.flush() Void! {
	if self.closed { return ok() }
	return flush_sink_pending(self)
}

// Waits until the queued bytes have been handed to the descriptor, then releases it.
// The descriptor is released even when the wait fails or is cancelled, and that
// failure is returned.
fn move DescriptorSink.close() Void! {
	if self.closed { return ok() }

	self.closed = true

	drained := flush_sink_pending(self)
	if self.owns and self.id >= 0 { msrt_fd_close(self.id) }
	self.out.clear()
	self.out_start = 0
	return drained
}

// Returns the process standard-input stream.
// ms: effect std.console.read
export fn stdin() ReadStream[Bytes] {
	return ReadStream[Bytes](DescriptorSource(0, owns: false, nonblock: false))
}

// ---- Standard output and error -------------------------------------------------------------------------------------

// Standard output, as text or bytes, sharing the runtime's process-wide buffer.
// Writes are buffered until a flush, process exit, the start of a child process, or a
// write to standard error. Closing does not flush: `stdout()` makes a fresh stream on
// each call, so a flush on close would turn every `stdout().write(...)` into a system
// call. `flush` returns the first failed write (a full disk, a closed descriptor), and
// `write` returns it once it is known. If output was lost and the program would
// otherwise have exited 0, the process exits 1. A broken pipe is not an error.
type StdoutText { }

fn var StdoutText.write(value String) Void! {
	return msstd_io_write_stdout(value)
}

fn var StdoutText.flush() Void! {
	return msstd_io_flush_stdout()
}

fn move StdoutText.close() Void! {
	return ok()
}

type StdoutBytes { }

fn var StdoutBytes.write(value Bytes) Void! {
	return msstd_io_write_bytes_stdout(value)
}

fn var StdoutBytes.flush() Void! {
	return msstd_io_flush_stdout()
}

fn move StdoutBytes.close() Void! {
	return ok()
}

// Standard error, as text or bytes.
type StderrText { }

fn var StderrText.write(value String) Void! {
	msrt_io_write_stderr(value)
}

fn var StderrText.flush() Void! {
	return ok()
}

fn move StderrText.close() Void! {
	return ok()
}

type StderrBytes { }

fn var StderrBytes.write(value Bytes) Void! {
	msrt_io_write_bytes_stderr(value)
}

fn var StderrBytes.flush() Void! {
	return ok()
}

fn move StderrBytes.close() Void! {
	return ok()
}

// Standard output as text.
// ms: effect std.console.write
export fn stdout() WriteStream[String] {
	return WriteStream[String](StdoutText())
}

// Standard output as bytes; it shares its buffer with `stdout()`.
// ms: effect std.console.write
export fn stdout_bytes() WriteStream[Bytes] {
	return WriteStream[Bytes](StdoutBytes())
}

// Standard error as text.
// ms: effect std.console.write
export fn stderr() WriteStream[String] {
	return WriteStream[String](StderrText())
}

// Standard error as bytes.
// ms: effect std.console.write
export fn stderr_bytes() WriteStream[Bytes] {
	return WriteStream[Bytes](StderrBytes())
}

// ---- Pipes ---------------------------------------------------------------------------------------------------------

// The reading end of a pipe: the one reader, ended by the last writer closing.
type PipeSource[T] {
	handle PipeHandle[T]?
}

fn var PipeSource[T].next() T?! {
	h := self.handle
	if h == null { return ok(null) }

	return pipe_next[T](h)
}

fn move PipeSource[T].close() Void! {
	h := self.handle
	self.handle = null
	if h != null { pipe_release[T](h, true, false) }
}

// One writing end of a pipe; closing it releases that writer.
type PipeSink[T] {
	handle PipeHandle[T]?
}

fn var PipeSink[T].write(value T) Void! {
	h := self.handle
	if h == null { return error(Error("the reader is gone", kind: "EBADF")) }

	return pipe_write[T](h, value)
}

fn var PipeSink[T].flush() Void! {
	h := self.handle
	if h == null { return ok() }

	return pipe_flush[T](h)
}

fn move PipeSink[T].close() Void! {
	h := self.handle
	self.handle = null
	if h != null { pipe_release[T](h, false, true) }
}

// An in-memory stream of whole values, in order, with any number of writers and one
// reader. A write hands the pipe the value: a plain value is copied, and a resource
// such as a `WriteStream` moves in, so a request can carry the way to answer it.
//
// `capacity` is the number of queued values above which a writer's `write` and `flush`
// wait. The pipe itself is not a writer: the reader ends once every writer from
// `writer()` has closed, so make the writers before reading. Closing the reader makes
// later writes fail with `EBADF`.
export opaque type Pipe[T] {
	// The shared pipe handle, nulled once closed.
	handle PipeHandle[T]?
	// Whether `reader` has handed out the reading end.
	taken Bool = false
}

// Returns a new writing end, like `dup` on a descriptor. Close it when done: the
// reader ends when every writer has closed. It is safe to call from a promise that
// owns the pipe, since each call makes a writer of its own.
fn Pipe[T].writer() WriteStream[T] {
	h := self.handle
	if h != null { pipe_add_writer[T](h) }
	return WriteStream[T](PipeSink[T](handle: h))
}

// Returns the reading end. A pipe has only one: later calls return a stream that is
// already at its end.
fn var Pipe[T].reader() ReadStream[T] {
	h := self.handle
	if self.taken or h == null { return ReadStream[T](PipeSource[T](handle: null)) }

	self.taken = true
	pipe_add_reader[T](h)
	return ReadStream[T](PipeSource[T](handle: h))
}

// Waits for the next value; returns `null` once every writer has closed. Unlike
// `reader()`, it takes no stream, so a consumer that only borrows the pipe, such as a
// promise, can use it. Use it instead of `reader()`, never together with it.
fn Pipe[T].receive() T?! {
	h := self.handle
	if h == null { return ok(null) }

	return pipe_next[T](h)
}

// Releases the reading end if `reader()` was never called.
fn move Pipe[T].close() Void! {
	h := self.handle
	self.handle = null
	if h != null { pipe_release[T](h, not self.taken, false) }
}

// Makes an in-memory pipe whose writers wait while more than `capacity` values are
// queued.
//
// <!-- manuscript-example: {"mode":"fragment","given":[]} -->
// ```manuscript
// import pipe from "@std/io/io.ms"
//
// var channel = pipe[Int](4)
// var writer = channel.writer()
// writer.write(1)?
// writer.write(2)?
// writer.close()?
// for value in channel.reader() {
//     print(value)
// }
// ```
export fn pipe[T](capacity UInt) Pipe[T] {
	return Pipe[T](handle: pipe_new[T](capacity))
}

// ---- Transforms ----------------------------------------------------------------------------------------------------

// Turns each input item into zero or more output items, then emits anything held
// back at the end. A custom step may wait.
export interface Transform[A, B] {
	// Takes one input item and appends to `out` the output items it completes, possibly
	// null.
	var fn step(value A, var out &List[B]) Void!
	// Called once at the end of the input; appends any held-back items to `out`.
	var fn finish(var out &List[B]) Void!
}

// A transform over a stream: its output collects in `out`, reversed after each step so
// `pop` moves the next one out.
type Through[A, B] {
	input ReadStream[A]
	transform Transform[A, B]
	out List[B]
	finished Bool
}

fn var Through[A, B].next() B?! {
	while true {
		item := self.out.pop()
		if item != null { return ok(item) }
		if self.finished { return ok(null) }

		step := self.input.next()?
		var wrote Void! = ok()
		value := step

		if value != null {
			wrote = self.transform.step(value, self.out)
		} else {
			self.finished = true
			wrote = self.transform.finish(self.out)
		}

		// A failed step's partial output is dropped, so the failure is the next
		// item.
		if wrote.is_error() {
			self.out = []
			return error(wrote.into_err())
		}

		if self.out.length() > 1 { self.out.reverse() }
	}
}

fn move Through[A, B].close() Void! {
	return self.input.close()
}

// Returns a stream of `transform`'s output over `input`. Closing it closes `input`.
export fn through[A, B](input ReadStream[A], transform Transform[A, B]) ReadStream[B] {
	return ReadStream[B](Through[A, B](input, transform, [], false))
}

// ---- Process streams -----------------------------------------------------------------------------------------------

// One of this process's three standard streams.
export enum StdStream {
	Input  // Standard input; once redirected it reads as end of file.
	Output  // Standard output; once redirected its writes are discarded.
	Error  // Standard error; once redirected its writes are discarded.
}

// Points one of the process's own standard streams at the null device (`/dev/null`,
// or `NUL` on Windows): input reads as end of file and output is discarded. This
// replaces the descriptor itself, so it also affects child processes started
// afterwards that inherit it. Buffered standard output is written first. The change
// cannot be undone.
// ms: effect std.console.write
export fn redirect_to_null(stream StdStream) Void! {
	return msstd_io_redirect_null(
		match stream {
			Input => 0
			Output => 1
			Error => 2
		}
	)
}

enum ReadStep {
	Chunk(data Bytes)
	End
	NotReady
}

fn fd_read_step(fd Int, cap UInt, check_ready Bool) ReadStep! {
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

fn fd_write_step(fd Int, data &Bytes, start UInt) UInt! {
	result := ms_fd_write_from(fd, bytes_ptr(data), data.length(), start)
	if result.is_error() {
		return error(Error(result.err().message.clone(), kind: "EIO"))
	}

	return ok(result.get())
}

type TaskReadLimit {
	previous Int
}

fn move TaskReadLimit.drop() Void {
	void msrt_task_read_ctl(1, self.previous)
}

fn task_read_limit(timeout_ns Int) TaskReadLimit {
	return TaskReadLimit(previous: msrt_task_read_ctl(0, timeout_ns))
}
