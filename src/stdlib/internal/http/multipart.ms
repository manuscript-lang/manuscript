import (
	Bytes, BytesBuilder from "@std/bytes.ms",
	Headers, Part, parse_headers from "@std/net/mime.ms",

	skip_blanks from "@std/internal/http/headers.ms",
	ByteCursor from "@std/internal/text/cursor.ms",
)

// Where the blank line ends a header block in `inner` (just after the CRLF that opens
// it): 0 for no headers, the offset of the CRLFCRLF, or null if there is none.
fn blank_line_at(inner &Bytes) UInt? {
	if inner.starts_with("\r\n".view_bytes()) { return 0 }
	return inner.index_of("\r\n\r\n".view_bytes())
}

// Returns the byte offset where a part's body begins once the blank line after its
// headers has arrived, or null if more bytes are needed.
fn find_part_data_start(section &Bytes) UInt? {
	padding := skip_blanks(section, 0, section.length())
	framed := section.view(padding, section.length())
	if framed.length() < 2 or not framed.starts_with("\r\n".view_bytes()) {
		return null
	}

	blank := blank_line_at(framed.view(2, framed.length()))
	if blank == null { return null }
	if blank == 0 { return padding + 4 }

	return padding + 2 + blank + 4
}

// Advances `cur` up to (not including) the first `stop` or `other`, or the end,
// returning the starting byte offset.
fn read_param_until(var cur &ByteCursor, stop, other UInt8) UInt {
	start := cur.at
	n := cur.raw.length()

	while cur.at < n {
		b := cur.raw.get(cur.at)
		if b == stop or b == other { break }

		cur.at += 1
	}

	return start
}

// Reads a quoted value after its opening quote, ending at the first quote followed by
// optional blanks and `;` or the end, and moves past that closing quote.
fn read_param_quoted(text &String, var cur &ByteCursor) String {
	cur.at += 1

	start := cur.at
	n := cur.raw.length()

	while cur.at < n {
		if cur.raw.get(cur.at) != b'"' {
			cur.at += 1
			continue
		}

		end := skip_blanks(cur.raw, cur.at + 1, n)

		if end >= n or cur.raw.get(end) == b';' {
			value := text.slice(start, cur.at)
			cur.at = end
			return value
		}

		cur.at += 1
	}

	return text.slice(start, cur.at)
}

fn read_param_bare(text &String, var cur &ByteCursor) String {
	start := cur.skip_until_byte(b';')
	return text.view(start, cur.at).trim().clone()
}

// The parameters of a part's Content-Disposition, read as browsers write them (the HTML
// multipart/form-data encoding): a quoted value takes every character literally, a
// backslash included, so `C:\x\y.txt` survives, and ends at the first quote followed by
// `;` or the end of the header. Browsers escape a quote in a name as `%22`, so no quote
// inside a value precedes a `;`. Names are lower-cased and the first of a repeated name
// wins.
fn disposition_params(text &String) Map[String, String] {
	raw := text.view_bytes()
	var cur = ByteCursor(raw: raw)
	var params = Map[String, String]()
	void cur.skip_until_byte(b';')

	while not cur.done() {
		cur.at += 1

		name_start := read_param_until(cur, b'=', b';')
		name_end := cur.at
		if not cur.eat(b'=') { continue }

		cur.skip_blanks()

		value := if cur.peek() == b'"' {
			read_param_quoted(text, cur)
		} else {
			read_param_bare(text, cur)
		}
		key := text.view(name_start, name_end).trim().lower()
		if not key.is_empty() and params.get(key) == null {
			params.add(key, value)
		}
	}

	return params
}

// A part with the field and file names its Content-Disposition header gives.
fn named_part(headers Headers, data Bytes) Part {
	var part = Part(headers: headers, data: data)
	disposition := part.headers.get("Content-Disposition")

	if disposition != null {
		params := disposition_params(disposition)
		part.name = params.get("name").clone()
		part.filename = params.get("filename").clone()
	}

	return part
}

// Builds one part from the bytes after a delimiter line's boundary: optional SP/HT, a
// CRLF, headers, a blank line and the body. When `body` is non-null, `section` holds
// only the header block and `body` is moved directly into `Part.data`.
fn make_part_with_body(section &Bytes, body Bytes?) Part! {
	padding := skip_blanks(section, 0, section.length())
	framed := section.view(padding, section.length())

	// The next delimiter right after this one's line: a part with no headers and no
	// body.
	if framed.is_empty() and body == null { return ok(Part(data: "".to_bytes())) }
	if not framed.starts_with("\r\n".view_bytes()) { return error(invalid_body()) }

	inner := framed.view(2, framed.length())
	blank := blank_line_at(inner)

	// Without a blank line the section is only headers (RFC 2046 makes the blank line
	// and body optional): the last header line's break is the delimiter's own.
	var header_end UInt = inner.length()
	var data_start UInt = inner.length()

	if blank != null {
		header_end = blank
		data_start = if blank == 0 { 2 } else { blank + 4 }
	}

	header_text := inner.view(0, header_end).decode_utf8()
	if header_text == null { return error(invalid_body()) }

	headers := parse_headers(header_text)?
	data := body or inner.view(data_start, inner.length()).clone()
	return ok(named_part(headers, data))
}

export fn make_part(section &Bytes) Part! {
	return make_part_with_body(section, null)
}

fn invalid_body() Error {
	return Error("MIME: invalid multipart body", kind: "EBADMSG")
}

// Cuts a byte stream at delimiter lines, buffering one part at a time. Confirmed bytes
// go into `pending`; only a delimiter-overlap suffix stays in `buffer` between chunks.
// Once a multi-chunk part's blank line is seen, its header block stays in `head_bytes`
// and `pending` holds only body bytes so finishing the part moves the body directly.
// `in_part` is false until the first delimiter has passed; `done` after the closing delimiter.
export type MultipartParts {
	delimiter, buffer, head_bytes Bytes
	pending BytesBuilder
	pending_size UInt
	in_part, done Bool
	max_part_bytes UInt?
}

// True when the incoming chunk cannot complete a delimiter across the seam with the
// held `buffer`, so the chunk need not be joined to it.
fn MultipartParts.seam_is_clear(value &Bytes) Bool {
	delim_len := self.delimiter.length()
	if not self.in_part or self.pending_size == 0 { return false }
	if value.length() < delim_len { return false }

	// Check only the narrow overlap seam between `self.buffer` and `value`.
	seam := self.buffer.concat(value.view(0, delim_len - 1))
	return seam.index_of(self.delimiter) == null
}

// The held bytes joined with the new chunk, without copying the chunk when only the
// held bytes can be confirmed first.
fn var MultipartParts.take_input(value Bytes) Bytes {
	if self.buffer.is_empty() { return value }

	if self.seam_is_clear(value) {
		self.pending.append_bytes(self.buffer)
		self.pending_size += self.buffer.length()
		self.buffer = "".to_bytes()
		return value
	}

	joined := self.buffer.concat(value)
	self.buffer = "".to_bytes()
	return joined
}

// True when `rem` is the closing delimiter's `--`.
fn MultipartParts.closes(rem &Bytes) Bool {
	if not self.in_part or self.pending_size != 0 { return false }
	return rem.length() >= 2 and rem.starts_with("--".view_bytes())
}

// Fails once a part of `held` bytes would pass `max_part_bytes`, keeping `rem` for a
// later read.
fn var MultipartParts.check_limit(rem &Bytes, held UInt) Void! {
	limit := self.max_part_bytes

	if limit != null {
		if held > limit {
			self.buffer = rem.clone()
			return error(Error("MIME: limit exceeded", kind: "EOVERFLOW"))
		}
	}
}

// Keeps the first `stop` bytes of `rem` as part data, splitting off the header block
// when its blank line is in them.
fn var MultipartParts.absorb(rem &Bytes, stop UInt) Void {
	if self.head_bytes.is_empty() and self.pending_size == 0 {
		data_start := find_part_data_start(rem.view(0, stop))

		if data_start != null and data_start > 0 {
			self.head_bytes = rem.view(0, data_start).clone()
			self.pending.append_bytes(rem.view(data_start, stop))
			self.pending_size += stop
			return
		}
	}

	self.pending.append_bytes(rem.view(0, stop))
	self.pending_size += stop
}

// Handles `rem` holding no delimiter: preamble text is dropped, part bytes are kept.
fn var MultipartParts.hold_tail(rem &Bytes) Void! {
	delim_len := self.delimiter.length()

	if not self.in_part {
		// Preamble text is ignored; keep only a tail that could start the delimiter.
		keep UInt := delim_len - 1
		size := rem.length()
		self.buffer = if size > keep {
			rem.view(size - keep, size).clone()
		} else {
			rem.clone()
		}
		return ok()
	}

	held := self.pending_size + rem.length()
	if held > delim_len { self.check_limit(rem, held - delim_len)? }

	// Only the trailing delimiter-length minus one bytes can match a future chunk.
	var stop UInt = 0
	if rem.length() + 1 > delim_len { stop = rem.length() + 1 - delim_len }

	if stop == 0 {
		self.buffer = rem.clone()
		return ok()
	}

	self.absorb(rem, stop)
	self.buffer = rem.view(stop, rem.length()).clone()
}

// Completes the part whose header block was kept apart and whose body is in `pending`.
fn var MultipartParts.finish_with_head(
	rem &Bytes, end UInt, var out &List[Part]
) Void! {
	self.pending.append_bytes(rem.view(0, end))

	body := self.pending.drain()
	part := make_part_with_body(self.head_bytes, body)

	if part.is_error() {
		self.buffer = rem.clone()
		return error(part.into_err())
	}

	self.head_bytes = "".to_bytes()
	self.pending_size = 0
	out.append(part.get())
}

// Completes a part whose bytes were buffered without a separate header block.
fn var MultipartParts.finish_buffered(rem &Bytes, end UInt, var out &List[Part]) Void! {
	self.pending.append_bytes(rem.view(0, end))

	section := self.pending.drain()
	part := make_part(section)

	if part.is_error() {
		// A caller may read again after a failed step; preserve its held bytes.
		self.pending.append_bytes(section.view(0, self.pending_size))
		self.buffer = rem.clone()
		return error(part.into_err())
	}

	self.pending_size = 0
	out.append(part.get())
}

// Completes the part that ends at the delimiter `end` bytes into `rem`.
fn var MultipartParts.finish_part(rem &Bytes, end UInt, var out &List[Part]) Void! {
	self.check_limit(rem, self.pending_size + end)?
	if not self.head_bytes.is_empty() { return self.finish_with_head(rem, end, out) }

	if self.pending_size == 0 {
		out.append(make_part(rem.view(0, end))?)
		return ok()
	}

	return self.finish_buffered(rem, end, out)
}

fn var MultipartParts.step(value Bytes, var out &List[Part]) Void! {
	if self.done { return ok() }

	delim_len := self.delimiter.length()
	cur := self.take_input(value)
	var pos UInt = 0
	total := cur.length()

	while true {
		rem := cur.view(pos, total)

		if self.closes(rem) {
			self.done = true
			break
		}

		if self.in_part and rem.length() < 2 {
			self.buffer = rem.clone()
			break
		}

		at := rem.index_of(self.delimiter)

		if at == null {
			self.hold_tail(rem)?
			break
		}

		if self.in_part { self.finish_part(rem, at, out)? }
		pos += at + delim_len
		self.in_part = true
	}
}

fn var MultipartParts.finish(var out &List[Part]) Void! {
	if self.done { return ok() }
	return error(invalid_body())
}

// The source that cuts a body delimited by `boundary` into parts.
export fn multipart_source(boundary &String, max_part_bytes UInt?) MultipartParts {
	return MultipartParts(
		delimiter: f"\r\n--{boundary}".to_bytes(), max_part_bytes: max_part_bytes,
		buffer: "\r\n".to_bytes(), head_bytes: "".to_bytes(), pending: BytesBuilder(),
		pending_size: 0, in_part: false, done: false
	)
}
