// ms: allow_effect std.clock.read

import (
	Bytes from "@std/bytes.ms",
	ReadStream, WriteStream from "@std/io/io.ms",
	read_all from "@std/io/streams.ms",
	caller_site, fail from "@std/test/test.ms",
)

/*
Misbehaving streams for testing code that reads and writes. Each wrapper takes its input first, like the
helpers in `@std/io/streams.ms`, so `from_bytes(data) | one_byte` is a reader that trickles.
`check_reader` checks that a `ReadStream[Bytes]` you wrote behaves like a well-formed stream.
*/
type OneByte {
	input ReadStream[Bytes]
	held Bytes
	offset UInt
}

fn var OneByte.next() Bytes?! {
	if self.offset >= self.held.length() {
		fresh := self.input.next()?
		if fresh == null { return ok(null) }
		if fresh.length() == 0 { return ok("".to_bytes()) }

		self.held = fresh
		self.offset = 0
	}

	start := self.offset
	self.offset = start + 1
	return ok(self.held.slice(start, start + 1)?)
}

fn move OneByte.close() Void! {
	return self.input.close()
}

// Returns `input` limited to one byte per read. This exposes code that assumes a read
// fills its buffer.
export fn one_byte(move input ReadStream[Bytes]) ReadStream[Bytes] {
	return ReadStream[Bytes](OneByte(input, "".to_bytes(), 0))
}

type FailAfter {
	input ReadStream[Bytes]
	remaining UInt
	cause Error
}

fn var FailAfter.next() Bytes?! {
	if self.remaining == 0 { return error(self.cause.clone()) }

	chunk := self.input.next()?
	data := chunk

	if data != null {
		if data.length() > self.remaining {
			head := data.slice(0, self.remaining)?
			self.remaining = 0
			return ok(head)
		}

		self.remaining -= data.length()
	}

	return ok(chunk)
}

fn move FailAfter.close() Void! {
	return self.input.close()
}

// Returns a stream that delivers `after` bytes of `input` and then fails every read
// with `cause`, even if `input` has ended. Use it to check that a parser reports a
// truncated or broken source instead of treating it as a clean end of input.
export fn fail_after(
	move input ReadStream[Bytes], after UInt, move cause Error
) ReadStream[Bytes] {
	return ReadStream[Bytes](FailAfter(input, after, cause))
}

type FailingSink {
	output WriteStream[Bytes]
	remaining UInt
	cause Error
}

fn var FailingSink.write(move value Bytes) Void! {
	size := value.length()

	if size <= self.remaining {
		self.remaining -= size
		return self.output.write(value)
	}

	// Like a full disk: the prefix that fits is written, then the write fails.
	prefix := self.remaining
	self.remaining = 0
	if prefix > 0 {
		self.output.write(value.slice(0, prefix)?)?
	}
	return error(self.cause.clone())
}

fn var FailingSink.flush() Void! {
	return self.output.flush()
}

fn move FailingSink.close() Void! {
	return self.output.close()
}

// Returns a writer that passes `after` bytes through to `output`, writes the part of
// the write that fits under the limit, and then fails that write and every later one
// with `cause`. Use it to check error handling on a full disk or closed pipe.
export fn fail_writer_after(
	move output WriteStream[Bytes], after UInt, move cause Error
) WriteStream[Bytes] {
	return WriteStream[Bytes](FailingSink(output, after, cause))
}

// Checks that `stream` yields `expected` bytes chunk by chunk, then stays ended.
fn check_chunked(var stream ReadStream[Bytes], expected UInt, site String) Void! {
	var total UInt = 0

	while true {
		chunk := stream.next()
		if chunk.is_error() { return fail("check_reader: a read failed", site) }

		piece := chunk.get()
		if piece == null { break }

		total += piece.length()
	}

	after_end := stream.next()
	if after_end.is_error() or (after_end.get() != null) {
		return fail(
			"check_reader: a read after end of input must return null again", site
		)
	}
	if total == expected { return ok(void) }

	return fail(
		f"check_reader: chunked reads returned {total} bytes, expected {expected}", site
	)
}

// Fails unless `read` produced exactly `expected`; `what` names the read for the
// message.
fn check_content(read Bytes!, expected Bytes, what, site String) Void! {
	if read.is_error() { return fail(f"check_reader: {what} failed", site) }
	if read.get() == expected { return ok(void) }

	return fail(
		f"check_reader: {what} read {read.get().length()} bytes, expected {expected.length()}; content differs",
		site,
	)
}

// Checks that `make` builds a well-behaved `ReadStream[Bytes]` over exactly
// `expected`: whole reads, one-byte reads, and an end of input that stays ended.
// `make` is called once per check, so each check starts from the beginning. Fails the
// test if any check does not hold.
export fn check_reader(
	make fn() ReadStream[Bytes],
	expected Bytes,
	site String = caller_site()
) Void! {
	check_content(read_all(make()), expected, "reading everything", site)?
	check_content(read_all(one_byte(make())), expected, "one-byte reads", site)?
	return check_chunked(make(), expected.length(), site)
}
