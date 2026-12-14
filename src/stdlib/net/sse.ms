// ms: allow_effect std.clock.read

// Server-Sent Events decoder implemented in Manuscript.
import (
	Bytes, BytesBuilder from "@std/bytes.ms",
	ReadStream, through from "@std/io/io.ms",

	within from "@std/internal/runtime/errors.ms",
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

// The transform state behind `sse_events`.
type Decoder {
	// Limits fixed when the decoder was created.
	limits SseLimits
	// Bytes of the line being assembled.
	line BytesBuilder = BytesBuilder()
	// Bytes counted against the event budget.
	event_bytes UInt = 0
	// True when the previous byte was CR, so an immediately following LF is
	// part of the same ending.
	carriage Bool = false
	// True once the first line has been assembled and the byte order mark has
	// been considered.
	started Bool = false
	// True while field lines have arrived since the last blank line.
	open_block Bool = false
	// The pending `event:` value, empty when unset.
	event_type String = ""
	// The pending `data:` lines.
	data List[String] = []
	// True after `finish`.
	closed Bool = false
	// The latest valid `retry:` value in milliseconds, or null if the stream sent none.
	retry_ms Int?
	// The last event ID, which persists across events.
	last_id String?
	// The first failure, repeated by later calls.
	failure Error?
}

// Records the first failure of `step` so later calls repeat it, and passes it on.
fn var Decoder.remember(step &Void!) Void! {
	if step.is_ok() { return ok(void) }

	failure := step.err().clone()
	self.failure = failure.clone()
	return error(failure)
}

fn Decoder.check_open() Void! {
	failure := self.failure
	if failure != null { return error(failure.clone()) }
	if self.closed { return error(Error("SSE invalid input", kind: "EINVAL")) }
}

// Handles the terminator at `end` of the line starting at `start`; a LF straight after
// a CR is the second half of one CRLF and ends nothing.
fn var Decoder.terminate(
	chunk &Bytes, start, end UInt, var events &List[SseEvent]
) Void! {
	byte := chunk.get(end)

	if byte == b'\n' and self.carriage and end == start {
		self.carriage = false
		return ok(void)
	}

	step := complete(self, chunk, start, end, events)
	self.carriage = byte == b'\r'
	return self.remember(step)
}

// Completes every line that ends inside `chunk`, then holds the unterminated tail.
fn var Decoder.lines(chunk &Bytes, var events &List[SseEvent]) Void! {
	total := chunk.length()
	var start UInt = 0
	var lf = chunk.index_of_byte(b'\n', 0) or total
	var cr = chunk.index_of_byte(b'\r', 0) or total

	while start < total {
		end := cr.min(lf)
		if end == total { break }

		self.terminate(chunk, start, end, events)?
		start = end + 1
		lf = next_at(chunk, b'\n', lf, start)
		cr = next_at(chunk, b'\r', cr, start)
	}

	if start == total { return ok(void) }

	self.carriage = false
	return self.remember(self.hold(chunk.view(start, total)))
}

fn var Decoder.step(value Bytes, var out &List[SseEvent]) Void! {
	self.check_open()?
	return self.lines(value, out)
}

fn var Decoder.finish(var out &List[SseEvent]) Void! {
	self.check_open()?
	self.closed = true
	if self.line.length() > 0 or self.open_block {
		return self.remember(
			error(
				Error(
					"SSE stream ended inside an event", kind: "EBADMSG"
				)
			)
		)
	}
}

// Buffers the unterminated tail of a chunk as part of the line being assembled.
fn var Decoder.hold(segment &Bytes) Void! {
	if not within(self.line.length() + segment.length(), self.limits.max_line_bytes) {
		return error(Error("SSE limit exceeded", kind: "EOVERFLOW"))
	}

	self.line.append_bytes(segment)
}

fn var Decoder.apply(line &String) Void {
	var field = line.clone()
	var value = ""
	colon := line.index_of(":")

	if colon != null {
		field = line.slice(0, colon)

		raw := line.slice(colon + 1, line.length())
		value = (raw.cut_prefix(" ") or raw).clone()
	}

	match field {
		"data" => self.data.append(value)
		"event" => self.event_type = value
		"id" => self.identify(value)
		"retry" => self.reconnect(value)
		_ => void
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
		input, Decoder(limits: limits.clone(), failure: failure)
	)
}

fn positive(limit UInt?) Bool {
	maximum := limit
	if maximum != null { return maximum > 0 }

	return true
}

// Finishes the line `chunk[start, end)` that ends at a terminator, joining it with any
// bytes held from earlier chunks.
fn complete(
	var decoder &Decoder, chunk &Bytes, start, end UInt, var events &List[SseEvent]
) Void! {
	if decoder.line.length() == 0 {
		if not within(end - start, decoder.limits.max_line_bytes) {
			return error(Error("SSE limit exceeded", kind: "EOVERFLOW"))
		}
		return end_line(decoder, chunk, start, end, events)
	}

	decoder.hold(chunk.view(start, end))?

	joined := decoder.line.drain()
	return end_line(decoder, joined, 0, joined.length(), events)
}

fn end_line(
	var decoder &Decoder, bytes &Bytes, start, end UInt, var events &List[SseEvent]
) Void! {
	var from = start

	if not decoder.started {
		decoder.started = true
		if bytes.view(start, end).starts_with("\u{feff}".view_bytes()) {
			from += 3
		}
	}

	if from == end {
		dispatch(decoder, events)
		return ok()
	}

	line := ok_or(
		bytes.view(from, end).decode_utf8(),
		Error("SSE line is not valid UTF-8", kind: "EBADMSG")
	)?
	if line.starts_with(":") { return ok() }

	decoder.event_bytes += end - from
	if not within(decoder.event_bytes, decoder.limits.max_event_bytes) {
		return error(Error("SSE limit exceeded", kind: "EOVERFLOW"))
	}

	decoder.open_block = true
	decoder.apply(line)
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
