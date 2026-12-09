// ms: allow_effect std.clock.read

import (
	Bytes, BytesBuilder from "@std/bytes.ms",
	ReadStream from "@std/io/io.ms",

	limit_exceeded from "@std/internal/errors.ms",
)

// Steps for streams. Each takes its input first, so a pipeline can be written with
// the `|` operator. A step pulls from its input only inside its own `next`, so a slow
// consumer slows every step and the source. Closing a step closes its input.

// Internal: lines of text, without their `\n` or `\r\n`, cut only at line ends. An
// unterminated last line comes at the end. `data` is the current chunk, `start` is
// the first unread byte in it, and `pending` buffers earlier unfinished fragments.
type Lines {
	input ReadStream[Bytes]
	data Bytes
	start UInt
	ended Bool
	pending BytesBuilder
	pending_size UInt
	pending_cr Bool
	max_bytes UInt?
}

// Internal: fails with `EOVERFLOW` when a line of `size` bytes is longer than the
// limit.
fn Lines.check(size UInt) Void! {
	limit := self.max_bytes
	if limit != null {
		if size > limit { return error(limit_exceeded()) }
	}
}

// Internal: decodes the held bytes in `[start, stop)` as one line. Bytes that are not
// UTF-8 fail with `EBADMSG` rather than becoming an empty line. The range is decoded
// in place, without first copying the line into a `Bytes`.
fn Lines.decode(start, stop UInt) String! {
	text := self.data.decode_utf8_range(start, stop)
	if text != null { return ok(text) }

	return error(Error("line is not valid UTF-8", kind: "EBADMSG"))
}

// Internal: the line held in `[start, stop)` of the current chunk, with a trailing CR
// dropped when `trim`; the next line starts at `resume`.
fn var Lines.take_held(stop, resume UInt, trim Bool) String! {
	var end = stop
	if trim and end > self.start and self.data.get_or(end - 1, 0) == 13 { end -= 1 }
	self.check(end - self.start)?

	from := self.start
	self.start = resume
	return self.decode(from, end)
}

// Internal: joins only a completed line. Incomplete chunks are appended directly into
// `pending` without intermediate slice/clone copies.
fn var Lines.take(stop UInt, terminated Bool) String! {
	resume := if terminated { stop + 1 } else { stop }
	if self.pending_size == 0 { return self.take_held(stop, resume, terminated) }

	size := self.pending_size + stop - self.start
	cr := if stop > self.start {
		self.data.get_or(stop - 1, 0) == 13
	} else {
		self.pending_cr
	}
	trimmed := if terminated and cr { size - 1 } else { size }
	self.check(trimmed)?
	if stop > self.start {
		self.pending.append_bytes(self.data.view(self.start, stop))
	}

	all := self.pending.drain()
	self.pending_size = 0
	self.pending_cr = false
	self.start = resume

	text := all.decode_utf8_range(0, trimmed)
	if text != null { return ok(text) }

	return error(Error("line is not valid UTF-8", kind: "EBADMSG"))
}

// Internal: reads the next chunk, moving what is left of the current one into
// `pending`, or marks the input ended.
fn var Lines.refill() Void! {
	// A trailing CR may belong to a split CRLF, so defer counting it until the
	// next chunk or EOF.
	rest := self.data.length() - self.start
	cr := if rest > 0 {
		self.data.get_or(self.data.length() - 1, 0) == 13
	} else {
		self.pending_cr
	}
	var size = self.pending_size + rest
	if cr { size -= 1 }
	self.check(size)?

	more := self.input.next()?

	if more == null {
		self.ended = true
		return ok(void)
	}

	if rest > 0 {
		self.pending.append_bytes(self.data.view(self.start, self.data.length()))
		self.pending_size += rest
		self.pending_cr = cr
	}

	self.data = more
	self.start = 0
}

// Internal: the final unterminated line at the end of input, or null when none is left.
fn var Lines.last_line() String?! {
	if self.pending_size == 0 and self.start >= self.data.length() { return ok(null) }
	return ok(self.take(self.data.length(), false)?)
}

fn var Lines.next() String?! {
	while true {
		end := self.data.index_of_byte(10, self.start)

		if end != null {
			if self.pending_size > 0 { return ok(self.take(end, true)?) }
			return ok(self.take_held(end, end + 1, true)?)
		}

		if self.ended { return self.last_line() }

		self.refill()?
	}
}

fn move Lines.close() Void! {
	return self.input.close()
}

// Reads lines of text from a byte stream such as `stdin()`. It splits `input` at
// `\n` and removes a trailing `\r`. A line longer than `max_bytes` returns
// `EOVERFLOW`, and a line that is not valid UTF-8 returns `EBADMSG`.
export fn lines(
	move input ReadStream[Bytes], max_bytes UInt? = null
) ReadStream[String] {
	return ReadStream[String](
		Lines(
			input, "".to_bytes(), 0, false, BytesBuilder(), 0, false, max_bytes
		)
	)
}

type Mapped[T, U] {
	input ReadStream[T]
	f fn(T) U
}

fn var Mapped[T, U].next() U?! {
	item := self.input.next()?
	value := item
	if value != null { return ok(self.f(value)) }

	return ok(null)
}

fn move Mapped[T, U].close() Void! {
	return self.input.close()
}

// Returns a stream of `f` applied to each item of `input`. Closing it closes
// `input`.
export fn map[T, U](move input ReadStream[T], move f fn(T) U) ReadStream[U] {
	return ReadStream[U](Mapped[T, U](input, f))
}

type Filtered[T] {
	input ReadStream[T]
	keep fn(T) Bool
}

fn var Filtered[T].next() T?! {
	while true {
		item := self.input.next()?
		value := item

		if value != null {
			if self.keep(value) { return ok(value) }
		} else {
			return ok(null)
		}
	}
}

fn move Filtered[T].close() Void! {
	return self.input.close()
}

// Returns a stream of the items of `input` for which `keep` is true, in order.
// Closing it closes `input`.
export fn filter[T](move input ReadStream[T], move keep fn(T) Bool) ReadStream[T] {
	return ReadStream[T](Filtered[T](input, keep))
}

// Internal: the first `left` items of another stream; it never pulls past them.
type Taker[T] {
	input ReadStream[T]
	left UInt
}

fn var Taker[T].next() T?! {
	if self.left == 0 { return ok(null) }

	item := self.input.next()?
	self.left -= 1
	return ok(item)
}

fn move Taker[T].close() Void! {
	return self.input.close()
}

// Returns a stream of at most the first `count` items of `input`, then the end. Later
// items are never read, so `take` can end an endless stream. A failed read does not
// count as an item. A `count` of 0 gives an empty stream. Closing it closes
// `input`.
export fn take[T](move input ReadStream[T], count UInt) ReadStream[T] {
	return ReadStream[T](Taker[T](input, count))
}
