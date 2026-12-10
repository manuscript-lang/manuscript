// ms: allow_effect std.clock.read

// Server-Sent Events decoder implemented in Manuscript.
import (
	Bytes, BytesBuilder from "@std/bytes.ms",
	ReadStream, through from "@std/io/io.ms",
)

// One dispatched event, with the `message` type used when no `event:` field was sent.
export type SseEvent {
	// The event type from the last `event:` field, or `message`.
	event String
	// Every `data:` line of the event joined with LF; a bare `data:` line gives an
	// empty line.
	data String
	// The last event ID in effect when the event was dispatched, or null if the stream
	// never set one.
	id String?
	// The latest valid `retry:` reconnection time in milliseconds sent up to this
	// event, or null if the stream sent none.
	retry Int?
}

// Optional byte limits for one line and for one event. A supplied limit must be
// positive.
export type SseLimits {
	// Largest line in bytes, excluding its line ending; null sets no limit.
	max_line_bytes UInt?
	// Largest total of all field lines in one event, excluding line endings and
	// comments; null sets no limit.
	max_event_bytes UInt?
}

// The position of the next `byte` at or after `from`, reusing `known` while it is still
// ahead.
fn next_at(chunk &Bytes, byte UInt8, known, from UInt) UInt {
	if known >= from { return known }
	return chunk.index_of_byte(byte, from) or chunk.length()
}

// Internal transform state behind `sse_events`.
type Decoder {
	// Limits fixed when the decoder was created.
	limits SseLimits
	// Internal: bytes of the line being assembled.
	line BytesBuilder
	// Internal: length of the line being assembled.
	line_bytes UInt
	// Internal: bytes counted against the event budget.
	event_bytes UInt
	// Internal: True when the previous byte was CR, so an immediately following LF is
	// part of the same ending.
	carriage Bool
	// Internal: True once the first line has been assembled and the byte order mark has
	// been considered.
	started Bool
	// Internal: True while field lines have arrived since the last blank line.
	open_block Bool
	// Internal: the pending `event:` value, empty when unset.
	event_type String
	// Internal: the pending `data:` lines.
	data List[String]
	// Internal: True after `finish`.
	closed Bool
	// The latest valid `retry:` value in milliseconds, or null if the stream sent none.
	retry_ms Int?
	// Internal: the last event ID, which persists across events.
	last_id String?
	// Internal: the first failure, repeated by later calls.
	failure Error?
}

// Records the first failure of `step` so later calls repeat it, and passes it on.
fn var Decoder.remember(step &Void!) Void! {
	if step.is_ok() { return ok(void) }

	failure := step.err().clone()
	self.failure = failure.clone()
	return error(failure)
}

// Handles the terminator at `end` of the line starting at `start`; a LF straight after
// a CR is the second half of one CRLF and ends nothing.
fn var Decoder.terminate(
	chunk &Bytes, start, end UInt, var events &List[SseEvent]
) Void! {
	byte := chunk.get(end)

	if byte == 10 and self.carriage and end == start {
		self.carriage = false
		return ok(void)
	}

	step := complete(self, chunk, start, end, events)
	self.carriage = byte == 13
	return self.remember(step)
}

// Completes every line that ends inside `chunk`, then holds the unterminated tail.
fn var Decoder.lines(chunk &Bytes, var events &List[SseEvent]) Void! {
	total := chunk.length()
	var start UInt = 0
	var lf = chunk.index_of_byte(10, 0) or total
	var cr = chunk.index_of_byte(13, 0) or total

	while start < total {
		end := if cr < lf { cr } else { lf }
		if end == total { break }

		self.terminate(chunk, start, end, events)?
		start = end + 1
		lf = next_at(chunk, 10, lf, start)
		cr = next_at(chunk, 13, cr, start)
	}

	if start == total { return ok(void) }

	self.carriage = false
	return self.remember(self.hold(chunk.slice(start, total).get()))
}

fn var Decoder.step(value Bytes, var out &List[SseEvent]) Void! {
	var events = List[SseEvent]()
	failure := self.failure
	if failure != null { return error(failure.clone()) }
	if self.closed { return error(Error("SSE invalid input", kind: "EINVAL")) }

	self.lines(value, events)?
	out.extend(events)
}

fn var Decoder.finish(var out &List[SseEvent]) Void! {
	failure := self.failure
	if failure != null { return error(failure.clone()) }
	if self.closed { return error(Error("SSE invalid input", kind: "EINVAL")) }

	self.closed = true

	if self.line_bytes > 0 or self.open_block {
		self.failure = Error("SSE stream ended inside an event", kind: "EBADMSG")
		return error(Error("SSE stream ended inside an event", kind: "EBADMSG"))
	}
}

// Buffers the unterminated tail of a chunk as part of the line being assembled.
fn var Decoder.hold(segment &Bytes) Void! {
	self.line_bytes += segment.length()
	if exceeds(self.line_bytes, self.limits.max_line_bytes) {
		return error(Error("SSE limit exceeded", kind: "EOVERFLOW"))
	}

	self.line.append_bytes(segment)
}

fn var Decoder.apply(line &String) Void {
	if line.starts_with("data:") {
		self.data.append(value_after(line, 5, line.starts_with("data: ")).clone())
	} else if line.starts_with("event:") {
		self.event_type = value_after(line, 6, line.starts_with("event: ")).clone()
	} else if line.starts_with("id:") {
		self.identify(value_after(line, 3, line.starts_with("id: ")))
	} else if line.starts_with("retry:") {
		self.reconnect(value_after(line, 6, line.starts_with("retry: ")))
	} else {
		self.apply_other(line)
	}
}

// Lines without a colon name a field with an empty value; other names are ignored.
fn var Decoder.apply_other(line &String) Void {
	if line.index_of(":") != null { return }

	if line == "data" {
		self.data.append("")
	} else if line == "event" {
		self.event_type = ""
	} else if line == "id" {
		self.identify("")
	} else if line == "retry" {
		self.reconnect("")
	}
}

// An ID containing NUL is ignored, so it neither replaces nor clears the last ID.
fn var Decoder.identify(value &String) Void {
	if value.contains("\u{0}") { return }

	self.last_id = value.clone()
}

// Only ASCII digits form a retry time; overflow and signs are ignored.
fn var Decoder.reconnect(value &String) Void {
	if (value.is_empty() or value.starts_with("-") or value.starts_with("+")) { return }

	milliseconds := value.parse_int()
	if milliseconds != null { self.retry_ms = milliseconds }
}

/*
Decodes a Server-Sent Events byte stream into events, in order.

Chunks may split any line, line ending or UTF-8 scalar. A stream with no partial line and no unfinished
event ends cleanly; otherwise the final read fails with `EBADMSG` and the unfinished event is never
dispatched. A malformed line or an exceeded limit fails the read, and the failure is final. Supplied limits
must be positive, otherwise the first read fails with `EINVAL`. Closing the result closes `input`.
*/
export fn sse_events(
	input ReadStream[Bytes], limits &SseLimits = SseLimits()
) ReadStream[SseEvent] {
	var failure Error? = null
	if not positive(limits.max_line_bytes) or not positive(limits.max_event_bytes) {
		failure = Error("SSE invalid input", kind: "EINVAL")
	}
	return through[Bytes, SseEvent](
		input,
		Decoder(
			limits: limits.clone(), retry_ms: null, last_id: null, line: BytesBuilder(),
			line_bytes: 0, event_bytes: 0, carriage: false, started: false,
			open_block: false, event_type: "", data: List[String](), failure: failure,
			closed: false
		),
	)
}

fn positive(limit UInt?) Bool {
	maximum := limit
	if maximum != null { return maximum > 0 }

	return true
}

fn exceeds(value UInt, limit UInt?) Bool {
	maximum := limit
	if maximum != null { return value > maximum }

	return false
}

// Finishes the line `chunk[start, end)` that ends at a terminator, joining it with any
// bytes held from earlier chunks.
fn complete(
	var decoder &Decoder, chunk &Bytes, start, end UInt, var events &List[SseEvent]
) Void! {
	if decoder.line_bytes == 0 {
		if exceeds(end - start, decoder.limits.max_line_bytes) {
			return error(Error("SSE limit exceeded", kind: "EOVERFLOW"))
		}
		return end_line(decoder, chunk, start, end, events)
	}

	decoder.hold(chunk.slice(start, end).get())?

	joined := decoder.line.drain()
	decoder.line_bytes = 0
	return end_line(decoder, joined, 0, joined.length(), events)
}

fn end_line(
	var decoder &Decoder, bytes &Bytes, start, end UInt, var events &List[SseEvent]
) Void! {
	var from = start

	if not decoder.started {
		decoder.started = true
		if bytes.slice(start, end).get().starts_with("\u{feff}".to_bytes()) {
			from += 3
		}
	}

	if from == end {
		dispatch(decoder, events)
		return ok()
	}

	line := ok_or(
		bytes.decode_utf8_range(from, end),
		Error("SSE line is not valid UTF-8", kind: "EBADMSG")
	)?
	if line.starts_with(":") { return ok() }

	decoder.event_bytes += end - from
	if exceeds(decoder.event_bytes, decoder.limits.max_event_bytes) {
		return error(Error("SSE limit exceeded", kind: "EOVERFLOW"))
	}

	decoder.open_block = true
	decoder.apply(line)
}

// The value after the colon, skipping one leading space when `spaced`.
fn value_after(line &String, colon_end UInt, spaced Bool) String {
	if spaced { return line.slice(colon_end + 1, line.length()) }
	return line.slice(colon_end, line.length())
}

fn dispatch(var decoder &Decoder, var events &List[SseEvent]) Void {
	if not decoder.data.is_empty() {
		var name = decoder.event_type.clone()
		if name == "" { name = "message" }
		events.append(SseEvent(
			name, decoder.data.join("\n"), decoder.last_id.clone(), decoder.retry_ms
		))
	}

	decoder.event_type = ""
	decoder.data = List[String]()
	decoder.event_bytes = 0
	decoder.open_block = false
}
