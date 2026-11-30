// ms: allow_effect std.clock.read

import (
	Bytes, BytesBuilder from "@std/bytes.ms",
	join_errors from "@std/core.ms",
	ReadStream, WriteStream from "@std/io/io.ms",

	msrt_task_read_whole from "@std/internal/promises.ms",
)

// Builds streams from values and drains them into values: `from_list`, `from_bytes`,
// `buffered_reader`, `buffered_writer`, `fold`, `collect`, `read_all` and `copy`.
// Steps between them are in `@std/io/steps.ms`; handing a stream to another thread is
// `@std/io/forward.ms`.

// Internal: the items of a list, in order. The list belongs to the stream and is held
// last item first, so `pop` moves the next one out.
type ListSource[T] {
	items List[T]
}

fn var ListSource[T].next() T?! {
	return ok(self.items.pop())
}

fn move ListSource[T].close() Void! {
	return ok()
}

// Returns a stream that yields the items of `items` in order and then ends.
export fn from_list[T](move items List[T]) ReadStream[T] {
	var reversed = items
	reversed.reverse()
	return ReadStream[T](ListSource[T](reversed))
}

// Internal: chunks of at most `chunk` bytes of `data`.
type BytesSource {
	data Bytes
	at, chunk Int
}

fn var BytesSource.next() Bytes?! {
	if self.chunk < 1 {
		return error(Error("I/O: chunk size must be positive", kind: "EINVAL"))
	}
	if self.at >= self.data.length() { return ok(null) }

	stop := (self.at + self.chunk).min(self.data.length())
	piece := self.data.slice(self.at, stop)?
	self.at = stop
	return ok(piece)
}

fn move BytesSource.close() Void! {
	return ok()
}

// Returns a stream that yields `data` in chunks of at most `chunk_bytes` bytes and
// then ends. A `chunk_bytes` below 1 makes the first read fail with `EINVAL`.
export fn from_bytes(move data Bytes, chunk_bytes Int = 65536) ReadStream[Bytes] {
	return ReadStream[Bytes](BytesSource(data, 0, chunk_bytes))
}

// Combines the items of `input` in order into one value: `f` takes the value so far
// and the next item, starting from `start`. A failed read returns its error.
export fn fold[T, S](move input ReadStream[T], start S, f fn(S, T) S) S! {
	var source = input
	var total = start
	for item in source {
		total = f(total, item)
	}
	return ok(total)
}

// Returns every item of `input`, in order. More than `max_items` items returns
// `EOVERFLOW`.
export fn collect[T](move input ReadStream[T], max_items Int? = null) List[T]! {
	var source = input
	var items List[T] = []

	for item in source {
		items.append(item)

		limit := max_items
		if limit != null {
			if items.length() > limit {
				return error(Error("I/O: limit exceeded", kind: "EOVERFLOW"))
			}
		}
	}

	return ok(items)
}

// Returns all bytes of `input`. More than `max_bytes` bytes returns `EOVERFLOW`.
export fn read_all(move input ReadStream[Bytes], max_bytes Int? = null) Bytes! {
	// A regular file comes in one piece while this task reads to the end; any other
	// reader gets chunks.
	previous := msrt_task_read_whole(1)
	result := read_chunks(input, max_bytes)
	msrt_task_read_whole(previous)
	return result
}

fn read_chunks(move input ReadStream[Bytes], max_bytes Int?) Bytes! {
	var source = input
	var all = BytesBuilder()
	var first Bytes? = null
	var total = 0

	for chunk in source {
		total += chunk.length()

		limit := max_bytes
		if limit != null {
			if total > limit {
				return error(Error("I/O: limit exceeded", kind: "EOVERFLOW"))
			}
		}

		// A stream that ends after one chunk (a file read in one piece) hands that
		// chunk back uncopied.
		held := first
		first = null
		if held != null { all.append_bytes(held) }

		if total == chunk.length() {
			first = chunk
		} else {
			all.append_bytes(chunk)
		}
	}

	// `first` gives up its chunk, so `ok` takes the chunk itself and not a copy of it.
	one := first
	first = null
	if one != null { return ok(one) }

	return ok(all.build())
}

// Moves every item of `input` to `output`, pulling the next item only after `write`
// accepts the last, then flushes `output`. Returns the number of items moved.
export fn copy[T](move input ReadStream[T], move output WriteStream[T]) Int! {
	var source = input
	var sink = output
	var count = 0

	for item in source {
		sink.write(item)?
		count += 1
	}

	sink.flush()?
	return ok(count)
}

// Internal: batches small byte writes into a `BytesBuilder` before forwarding them.
type BufferedSink {
	output WriteStream[Bytes]
	buffer BytesBuilder
	buffered, limit Int
}

fn var BufferedSink.write(move value Bytes) Void! {
	if self.limit < 1 {
		return error(Error("I/O: buffer size must be positive", kind: "EINVAL"))
	}
	if value.is_empty() { return ok() }
	if self.buffered == 0 and value.length() >= self.limit {
		return self.output.write(value)
	}

	if self.buffered > 0 and self.buffered + value.length() >= self.limit {
		chunk := self.buffer.drain()
		self.buffered = 0
		self.output.write(chunk)?
		if value.length() >= self.limit {
			return self.output.write(value)
		}
	}

	self.buffer.append_bytes(value)
	self.buffered += value.length()
}

fn var BufferedSink.flush() Void! {
	if self.limit < 1 {
		return error(Error("I/O: buffer size must be positive", kind: "EINVAL"))
	}

	if self.buffered > 0 {
		chunk := self.buffer.drain()
		self.buffered = 0
		self.output.write(chunk)?
	}

	return self.output.flush()
}

fn move BufferedSink.close() Void! {
	var drain_error Error? = null

	if self.buffered > 0 {
		written := self.output.write(self.buffer.build())

		if written.is_error() {
			drain_error = written.err().clone()
		} else {
			flushed := self.output.flush()
			if flushed.is_error() {
				drain_error = flushed.err().clone()
			}
		}
	}

	closed := self.output.close()
	first := drain_error

	if first != null {
		if closed.is_error() {
			combined := join_errors([first.clone(), closed.err().clone()])
			if combined != null { return error(combined) }
		}

		return error(first)
	}

	return closed
}

// Wraps `output` so small byte writes are batched into chunks of roughly
// `buffer_bytes` before calling the underlying sink. Writes at least `buffer_bytes`
// long pass through without extra copying once any pending bytes are flushed; `flush`
// and `close` drain pending bytes. A `buffer_bytes` below 1 fails on the first write
// or flush with `EINVAL`.
export fn buffered_writer(
	move output WriteStream[Bytes],
	buffer_bytes Int = 65536,
) WriteStream[Bytes] {
	return WriteStream[Bytes](
		BufferedSink(
			output: output,
			buffer: BytesBuilder(),
			buffered: 0,
			limit: buffer_bytes,
		)
	)
}

// Internal: coalesces small incoming byte chunks up to `chunk` bytes.
type BufferedSource {
	input ReadStream[Bytes]
	buffer BytesBuilder
	buffered, chunk Int
	done Bool
}

fn var BufferedSource.next() Bytes?! {
	if self.chunk < 1 {
		return error(Error("I/O: chunk size must be positive", kind: "EINVAL"))
	}
	if self.done { return ok(null) }

	while self.buffered < self.chunk {
		piece := self.input.next()?

		if piece == null {
			self.done = true
			if self.buffered == 0 { return ok(null) }

			out := self.buffer.drain()
			self.buffered = 0
			return ok(out)
		}

		if self.buffered == 0 and piece.length() >= self.chunk {
			return ok(piece)
		}

		self.buffer.append_bytes(piece)
		self.buffered += piece.length()
	}

	out := self.buffer.drain()
	self.buffered = 0
	return ok(out)
}

fn move BufferedSource.close() Void! {
	return self.input.close()
}

// Wraps `input` so small incoming chunks are coalesced into chunks of at least
// `chunk_bytes` bytes (or whatever remains at end of stream). Incoming chunks already
// at least `chunk_bytes` long pass through without extra copying. A `chunk_bytes`
// below 1 fails on the first read with `EINVAL`.
export fn buffered_reader(
	move input ReadStream[Bytes],
	chunk_bytes Int = 65536,
) ReadStream[Bytes] {
	return ReadStream[Bytes](
		BufferedSource(
			input: input,
			buffer: BytesBuilder(),
			buffered: 0,
			chunk: chunk_bytes,
			done: false,
		)
	)
}
