import (
	Bytes, BytesBuilder from "@std/bytes.ms",
	Headers, Part, parse_headers from "@std/net/mime.ms",
)

// The length of the SP/HT run RFC 2046 permits before a delimiter line's CRLF.
fn space_run(section Bytes) UInt {
	var padding UInt = 0

	while padding < section.length() {
		byte := section.get(padding)
		if byte != 32 and byte != 9 { break }

		padding += 1
	}

	return padding
}

// Where the blank line ends a header block in `inner` (just after the CRLF that opens
// it): 0 for no headers, the offset of the CRLFCRLF, or null if there is none.
fn blank_line_at(inner Bytes) UInt? {
	if inner.starts_with("\r\n".view_bytes()) { return 0 }
	return inner.index_of("\r\n\r\n".view_bytes())
}

// Returns the byte offset where a part's body begins once the blank line after its
// headers has arrived, or null if more bytes are needed.
export fn find_part_data_start(section Bytes) UInt? {
	padding := space_run(section)
	framed := section.view(padding, section.length())
	if framed.length() < 2 or not framed.starts_with("\r\n".view_bytes()) {
		return null
	}

	blank := blank_line_at(framed.view(2, framed.length()))
	if blank == null { return null }
	if blank == 0 { return padding + 4 }

	return padding + 2 + blank + 4
}

// A cursor over the characters of a Content-Disposition value.
type ParamScan {
	cs List[String]
	at UInt
}

// The character at the cursor, or "" at the end.
fn ParamScan.peek() String {
	if self.at < self.cs.length() { return self.cs[self.at].clone() }
	return ""
}

fn var ParamScan.skip_blanks() Void {
	while self.peek() == " " or self.peek() == "\t" {
		self.at += 1
	}
}

// Reads up to (not including) the first `stop` or `other`, or the end.
fn var ParamScan.read_until(stop, other String) String {
	var text = ""

	while self.at < self.cs.length() and self.peek() != stop and self.peek() != other {
		text += self.cs[self.at]
		self.at += 1
	}

	return text
}

// Reads an unquoted value, trimmed.
fn var ParamScan.read_bare() String {
	return self.read_until(";", ";").trim().clone()
}

// Reads a quoted value after its opening quote, ending at the first quote followed by
// optional blanks and `;` or the end, and moves past that closing quote.
fn var ParamScan.read_quoted() String {
	self.at += 1

	var value = ""
	count := self.cs.length()

	while self.at < count {
		var end UInt = self.at + 1
		while end < count and (self.cs[end] == " " or self.cs[end] == "\t") { end += 1 }

		if self.cs[self.at] == "\"" and (end >= count or self.cs[end] == ";") {
			self.at = end
			return value
		}

		value += self.cs[self.at]
		self.at += 1
	}

	return value
}

// The parameters of a part's Content-Disposition, read as browsers write them (the HTML
// multipart/form-data encoding): a quoted value takes every character literally, a
// backslash included, so `C:\x\y.txt` survives, and ends at the first quote followed by
// `;` or the end of the header. Browsers escape a quote in a name as `%22`, so no quote
// inside a value precedes a `;`. Names are lower-cased and the first of a repeated name
// wins.
export fn disposition_params(text String) Map[String, String] {
	var scan = ParamScan(cs: text.chars().clone(), at: 0)
	var params = Map[String, String]()
	void scan.read_until(";", ";")

	while scan.at < scan.cs.length() {
		scan.at += 1

		name := scan.read_until("=", ";")
		if scan.peek() != "=" { continue }

		scan.at += 1
		scan.skip_blanks()

		value := if scan.peek() == "\"" { scan.read_quoted() } else { scan.read_bare() }
		key := name.trim().lower()
		if not key.is_empty() and params.get(key) == null {
			params.add(key, value)
		}
	}

	return params
}

// A part with the field and file names its Content-Disposition header gives.
fn named_part(move headers Headers, move data Bytes) Part {
	var part = Part(headers: headers, data: data)
	disposition := part.headers.get("Content-Disposition")

	if disposition != null {
		params := disposition_params(disposition)
		part.name = params.get_or("name", "").clone()
		part.filename = params.get_or("filename", "").clone()
	}

	return part
}

// Builds one part from the bytes after a delimiter line's boundary: optional SP/HT, a
// CRLF, headers, a blank line and the body. When `body` is non-null, `section` holds
// only the header block and `body` is moved directly into `Part.data`.
export fn make_part_with_body(section Bytes, move body Bytes?) Part! {
	padding := space_run(section)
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

	header_text := inner.decode_utf8_range(0, header_end)
	if header_text == null { return error(invalid_body()) }

	headers := parse_headers(header_text)?
	data := body or inner.view(data_start, inner.length()).clone()
	return ok(named_part(headers, data))
}

export fn make_part(section Bytes) Part! {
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
fn MultipartParts.seam_is_clear(value Bytes) Bool {
	delim_len := self.delimiter.length()
	if not self.in_part or self.pending_size == 0 { return false }
	if value.length() < delim_len { return false }

	// Check only the narrow overlap seam between `self.buffer` and `value`.
	seam := self.buffer.concat(value.view(0, delim_len - 1))
	return seam.index_of(self.delimiter) == null
}

// The held bytes joined with the new chunk, without copying the chunk when only the
// held bytes can be confirmed first.
fn var MultipartParts.take_input(move value Bytes) Bytes {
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
fn MultipartParts.closes(rem Bytes) Bool {
	if not self.in_part or self.pending_size != 0 { return false }
	return rem.length() >= 2 and rem.starts_with("--".view_bytes())
}

// Fails once a part of `held` bytes would pass `max_part_bytes`, keeping `rem` for a
// later read.
fn var MultipartParts.check_limit(rem Bytes, held UInt) Void! {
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
fn var MultipartParts.absorb(rem Bytes, stop UInt) Void {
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
fn var MultipartParts.hold_tail(rem Bytes) Void! {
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
fn var MultipartParts.finish_with_head(rem Bytes, end UInt, var out List[Part]) Void! {
	self.pending.append_bytes(rem.view(0, end))

	body := self.pending.drain()
	part := make_part_with_body(self.head_bytes, body)

	if part.is_error() {
		self.buffer = rem.clone()
		return error(part.err().clone())
	}

	self.head_bytes = "".to_bytes()
	self.pending_size = 0
	out.append(part.get())
}

// Completes a part whose bytes were buffered without a separate header block.
fn var MultipartParts.finish_buffered(rem Bytes, end UInt, var out List[Part]) Void! {
	self.pending.append_bytes(rem.view(0, end))

	section := self.pending.drain()
	part := make_part(section)

	if part.is_error() {
		// A caller may read again after a failed step; preserve its held bytes.
		self.pending.append_bytes(section.view(0, self.pending_size))
		self.buffer = rem.clone()
		return error(part.err().clone())
	}

	self.pending_size = 0
	out.append(part.get())
}

// Completes the part that ends at the delimiter `end` bytes into `rem`.
fn var MultipartParts.finish_part(rem Bytes, end UInt, var out List[Part]) Void! {
	self.check_limit(rem, self.pending_size + end)?
	if not self.head_bytes.is_empty() { return self.finish_with_head(rem, end, out) }

	if self.pending_size == 0 {
		out.append(make_part(rem.view(0, end))?)
		return ok()
	}

	return self.finish_buffered(rem, end, out)
}

fn var MultipartParts.step(move value Bytes, var out List[Part]) Void! {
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

fn var MultipartParts.finish(var out List[Part]) Void! {
	if self.done { return ok() }
	return error(invalid_body())
}
