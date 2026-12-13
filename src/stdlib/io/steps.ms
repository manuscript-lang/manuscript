// ms: allow_effect std.clock.read

import (
	Bytes, BytesBuilder from "@std/bytes.ms",
	ReadStream from "@std/io/io.ms",

	limit_exceeded from "@std/internal/runtime/errors.ms",
)

// Steps for streams. Each takes its input first, so a pipeline can be written with
// the `|` operator. A step pulls from its input only inside its own `next`, so a slow
// consumer slows every step and the source. Closing a step closes its input.

// Lines of text, without their `\n` or `\r\n`, cut only at line ends. An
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

fn var Lines.next() String?! {
	while true {
		end := self.data.index_of_byte(10, self.start)

		if end != null {
			if self.pending_size > 0 { return ok(take_line(self, end, true)?) }
			return ok(take_held_line(self, end, end + 1, true)?)
		}

		if self.ended { return last_line(self) }

		refill_lines(self)?
	}
}

fn move Lines.close() Void! {
	return self.input.close()
}

fn check_line_size(lines &Lines, size UInt) Void! {
	limit := lines.max_bytes
	if limit != null {
		if size > limit { return error(limit_exceeded()) }
	}
}

// Decodes the held bytes in `[start, stop)` as one line. Bytes that are not
// UTF-8 fail with `EBADMSG` rather than becoming an empty line. The range is decoded
// in place, without first copying the line into a `Bytes`.
fn decode_line(lines &Lines, start, stop UInt) String! {
	text := lines.data.view(start, stop).decode_utf8()
	if text != null { return ok(text) }

	return error(Error("line is not valid UTF-8", kind: "EBADMSG"))
}

fn take_held_line(var lines &Lines, stop, resume UInt, trim Bool) String! {
	var end = stop
	if trim and end > lines.start and lines.data.get_or(end - 1, 0) == b'\r' {
		end -= 1
	}
	check_line_size(lines, end - lines.start)?

	from := lines.start
	lines.start = resume
	return decode_line(lines, from, end)
}

fn take_line(var lines &Lines, stop UInt, terminated Bool) String! {
	resume := if terminated { stop + 1 } else { stop }
	if lines.pending_size == 0 {
		return take_held_line(lines, stop, resume, terminated)
	}

	size := lines.pending_size + stop - lines.start
	cr := if stop > lines.start {
		lines.data.get_or(stop - 1, 0) == b'\r'
	} else {
		lines.pending_cr
	}
	trimmed := if terminated and cr { size - 1 } else { size }
	check_line_size(lines, trimmed)?
	if stop > lines.start {
		lines.pending.append_bytes(lines.data.view(lines.start, stop))
	}

	all := lines.pending.drain()
	lines.pending_size = 0
	lines.pending_cr = false
	lines.start = resume

	text := all.view(0, trimmed).decode_utf8()
	if text != null { return ok(text) }

	return error(Error("line is not valid UTF-8", kind: "EBADMSG"))
}

fn refill_lines(var lines &Lines) Void! {
	// A trailing CR may belong to a split CRLF, so defer counting it until the
	// next chunk or EOF.
	rest := lines.data.length() - lines.start
	cr := if rest > 0 {
		lines.data.get_or(lines.data.length() - 1, 0) == b'\r'
	} else {
		lines.pending_cr
	}
	var size = lines.pending_size + rest
	if cr { size -= 1 }
	check_line_size(lines, size)?

	more := lines.input.next()?

	if more == null {
		lines.ended = true
		return ok(void)
	}

	if rest > 0 {
		lines.pending.append_bytes(lines.data.view(lines.start, lines.data.length()))
		lines.pending_size += rest
		lines.pending_cr = cr
	}

	lines.data = more
	lines.start = 0
}

fn last_line(var lines &Lines) String?! {
	if lines.pending_size == 0 and lines.start >= lines.data.length() {
		return ok(null)
	}
	return ok(take_line(lines, lines.data.length(), false)?)
}

// Reads lines of text from a byte stream such as `stdin()`. It splits `input` at
// `\n` and removes a trailing `\r`. A line longer than `max_bytes` returns
// `EOVERFLOW`, and a line that is not valid UTF-8 returns `EBADMSG`.
export fn lines(input ReadStream[Bytes], max_bytes UInt?) ReadStream[String] {
	return ReadStream[String](
		Lines(
			input, "".to_bytes(), 0, false, BytesBuilder(), 0, false, max_bytes
		)
	)
}

type Mapped[T, U] {
	input ReadStream[T]
	f fn(&T) U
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
export fn map[T, U](input ReadStream[T], move f fn(&T) U) ReadStream[U] {
	return ReadStream[U](Mapped[T, U](input, f))
}

type Filtered[T] {
	input ReadStream[T]
	keep fn(&T) Bool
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
export fn filter[T](input ReadStream[T], move keep fn(&T) Bool) ReadStream[T] {
	return ReadStream[T](Filtered[T](input, keep))
}

// The first `left` items of another stream; it never pulls past them.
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
export fn take[T](input ReadStream[T], count UInt) ReadStream[T] {
	return ReadStream[T](Taker[T](input, count))
}
