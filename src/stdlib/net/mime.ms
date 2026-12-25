import (
	Bytes, BytesBuilder from "@std/bytes.ms",
	ReadStream, through from "@std/io/io.ms",

	skip_blanks from "@std/internal/http/headers.ms",
	ByteCursor from "@std/internal/text/ascii.ms",
)

/*
MIME building blocks: media types, header blocks, and multipart bodies.
`parse_media_type` splits `text/html; charset=utf-8`; `parse_headers` reads an RFC 5322 style
header block (folded lines joined, names kept as written, lookup case-insensitive);
`parse_multipart` and `encode_multipart` read and write `multipart/form-data` and `multipart/mixed` bodies.

<!-- manuscript-example: {"mode":"fragment","given":[]} -->
```manuscript
import parse_media_type, media_type_for_extension from "@std/net/mime.ms"
print(media_type_for_extension(".json") or "") // "application/json"
charset := (parse_media_type("text/html; charset=utf-8")?).params.get("charset")
print(charset or "")                                // "utf-8"
```
*/

// A parsed media type with lower-cased `essence` and parameters keyed by lower-cased
// name.
export type MediaType {
	// Lower-cased `type/subtype`, such as `text/html`.
	essence String
	// Parameters such as `charset` or `boundary`; quoted values are unquoted.
	params Map[String, String] = Map[String, String]()
}

// Formats the media type as `essence; name=value`, quoting values that are not simple
// tokens.
fn MediaType.to_string() String {
	var out = self.essence.clone()
	for entry in self.params {
		out += f"; {entry.key}={quote_value(entry.value)}"
	}
	return out
}

// One header field. `name` keeps the sender's spelling; `value` has folding removed.
export type HeaderField {
	// Field name as written, without the colon.
	name String
	// Field value with leading and trailing space trimmed and folded lines joined by
	// one space.
	value String
}

// A parsed header block that can be looked up by name regardless of case.
export type Headers {
	// Fields in the order they appeared; repeated names stay separate entries.
	fields List[HeaderField] = List[HeaderField]()
}

// Returns the first value for `name` as a view, ignoring case, or null.
fn hold Headers.get(name &String) &String? {
	for field in self.fields {
		if field.name.ascii_equal_fold(name) { return field.value }
	}
	return null
}

// Returns every value for `name`, ignoring case, in order.
fn Headers.get_all(name &String) List[String] {
	return self.fields.filter(field => field.name.ascii_equal_fold(name)).map(
		field => (field.value.clone())
	)
}

// Formats the block as `Name: value` lines, each ending in CRLF.
fn Headers.to_string() String {
	var out = ""
	for field in self.fields {
		out += f"{field.name}: {field.value}\r\n"
	}
	return out
}

// One multipart part: its headers, the `name` and `filename` from Content-Disposition,
// and body bytes. The two names are read as browsers write them: a quoted value is
// literal, a backslash included, and a quote in it is `%22`.
export type Part {
	// Part body without the delimiter line breaks.
	data Bytes
	// Part header fields; `Content-Disposition` and `Content-Type` live here.
	headers Headers = Headers()
	// Form field name from `Content-Disposition`, or null without one.
	name String?
	// Uploaded file name from `Content-Disposition`, or null for a part that is not a
	// file.
	filename String?
}

// The media type of each file extension; text types carry `charset=utf-8`.
MEDIA_TYPES Map[String, String] := {
	"html": "text/html; charset=utf-8", "htm": "text/html; charset=utf-8",
	"css": "text/css; charset=utf-8", "js": "text/javascript; charset=utf-8",
	"mjs": "text/javascript; charset=utf-8", "txt": "text/plain; charset=utf-8",
	"csv": "text/csv; charset=utf-8", "md": "text/markdown; charset=utf-8",
	"xml": "text/xml; charset=utf-8", "json": "application/json",
	"pdf": "application/pdf", "zip": "application/zip", "gz": "application/gzip",
	"tar": "application/x-tar", "wasm": "application/wasm", "toml": "application/toml",
	"yaml": "application/yaml", "yml": "application/yaml", "png": "image/png",
	"jpg": "image/jpeg", "jpeg": "image/jpeg", "gif": "image/gif", "webp": "image/webp",
	"svg": "image/svg+xml", "ico": "image/x-icon", "mp3": "audio/mpeg",
	"wav": "audio/wav", "mp4": "video/mp4", "webm": "video/webm", "woff": "font/woff",
	"woff2": "font/woff2", "ttf": "font/ttf"
}
// The first extension registered for each media type, parameters left out.
FIRST_EXTENSIONS Map[String, String] := {
	"text/html": "html", "text/css": "css", "text/javascript": "js",
	"text/plain": "txt", "text/csv": "csv", "text/markdown": "md", "text/xml": "xml",
	"application/json": "json", "application/pdf": "pdf", "application/zip": "zip",
	"application/gzip": "gz", "application/x-tar": "tar", "application/wasm": "wasm",
	"application/toml": "toml", "application/yaml": "yaml", "image/png": "png",
	"image/jpeg": "jpg", "image/gif": "gif", "image/webp": "webp",
	"image/svg+xml": "svg", "image/x-icon": "ico", "audio/mpeg": "mp3",
	"audio/wav": "wav", "video/mp4": "mp4", "video/webm": "webm", "font/woff": "woff",
	"font/woff2": "woff2", "font/ttf": "ttf"
}

// Returns the media type for a file extension, with or without the leading dot and in
// any case, or null when unknown. Text types include `charset=utf-8`, as in
// `text/html; charset=utf-8`.
export fn media_type_for_extension(extension &String) String? {
	lowered := extension.lower()
	key := lowered.cut_prefix(".") or lowered
	return MEDIA_TYPES.get(key).clone()
}

// Returns the first extension, with its dot, registered for a media type (parameters
// ignored), or null.
export fn extension_for_media_type(media_type &String) String? {
	wanted := media_type.split(";")[0].trim().lower()
	found := FIRST_EXTENSIONS.get(wanted)
	if found == null { return null }

	return f".{found}"
}

fn invalid_media_type() Error {
	return Error("MIME: invalid media type", kind: "EBADMSG")
}

// Parses `type/subtype; name=value; name="quoted value"`. Names and the essence are
// lower-cased. A missing slash, an empty part, a parameter without `=`, or an
// unterminated quote returns `EBADMSG`.
export fn parse_media_type(text &String) MediaType! {
	pieces := split_params(text)
	essence := pieces[0].trim().lower()
	parts := essence.split("/")
	if (
		parts.length() != 2 or parts[0].is_empty() or parts[1].is_empty()
		or essence.contains(" ")
	) {
		return error(invalid_media_type())
	}

	var params = Map[String, String]()

	for i in 1..pieces.length() {
		piece := pieces[i].trim()
		if piece.is_empty() { continue }

		at := piece.index_of("=")
		if at == null { return error(invalid_media_type()) }

		name := piece.view(0, at).trim().lower()
		raw := piece.view((at) + 1, piece.length()).trim()
		if name.is_empty() { return error(invalid_media_type()) }

		value := unquote(raw)
		if value == null { return error(invalid_media_type()) }

		params.add(name, value)
	}

	return ok(MediaType(essence: essence, params: params))
}

// Splits on `;` outside double quotes.
fn split_params(text &String) List[String] {
	raw := text.view_bytes()
	var pieces = List[String]()
	var start UInt = 0
	var quoted = false
	var escaped = false

	for i in 0..raw.length() {
		b := raw[i]

		if escaped {
			escaped = false
		} else if quoted and b == b'\\' {
			escaped = true
		} else if b == b'"' {
			quoted = not quoted
		} else if b == b';' and not quoted {
			pieces.append(text.view(start, i).clone())
			start = i + 1
		}
	}

	pieces.append(text.view(start, raw.length()).clone())
	return pieces
}

// Returns the unquoted value, or null unless an unescaped quote closes it at the very
// end.
fn unquote(raw &String) String? {
	if not raw.starts_with("\"") { return raw.clone() }

	bytes := raw.view_bytes()
	var out = BytesBuilder()
	var escaped = false
	var closed = false

	for i in 1..bytes.length() {
		if closed { return null }

		b := bytes[i]

		if escaped {
			out.append(b)
			escaped = false
		} else if b == b'\\' {
			escaped = true
		} else if b == b'"' {
			closed = true
		} else {
			out.append(b)
		}
	}

	if not closed { return null }

	return out.build().decode_utf8()
}

fn is_token(value &String) Bool {
	if value.is_empty() { return false }
	return not value.contains_any(" \t\"(),/:;<=>?@[\\]{}")
}

// Line breaks cannot appear in a header value, so they are written as `%0D` and `%0A`,
// as browsers do for form field and file names. Without this a name carrying a line
// break would inject header lines into the part.
fn quote_value(value &String) String {
	safe := value.replace_each({"\r": "%0D", "\n": "%0A"})
	if is_token(safe) { return safe }

	escaped := safe.replace_each({"\\": "\\\\", "\"": "\\\""})
	return f"\"{escaped}\""
}

// A form field or file name as browsers write it in Content-Disposition: always quoted,
// a quote, CR and LF as
// `%22`, `%0D` and `%0A`, everything else, a backslash included, as it is. `parse_multipart` reads it back.
fn form_value(value &String) String {
	safe := value.replace_each({"\r": "%0D", "\n": "%0A", "\"": "%22"})
	return f"\"{safe}\""
}

// Parses a header block (up to the first blank line). Continuation lines starting with
// space or tab join the previous value with one space. A line without a colon, or a
// fold before any field, returns `EBADMSG`.
export fn parse_headers(text &String) Headers! {
	var fields = List[HeaderField]()

	for raw in text.lines() {
		line := raw.trim_end_chars("\r")
		if line.is_empty() { break }

		if line.starts_with(" ") or line.starts_with("\t") {
			if fields.is_empty() {
				return error(Error("MIME: invalid header", kind: "EBADMSG"))
			}

			last := fields.length() - 1
			fields[last] = HeaderField(
				name: fields[last].name.clone(),
				value: f"{fields[last].value} {line.trim()}"
			)
			continue
		}

		at := line.index_of(":")
		if (at == null) or (at) == 0 {
			return error(Error("MIME: invalid header", kind: "EBADMSG"))
		}

		fields.append(HeaderField(
			name: line.view(0, at).trim().clone(),
			value: line.view((at) + 1, line.length()).trim().clone()
		))
	}

	return ok(Headers(fields: fields))
}

// Returns the boundary parameter of a `multipart/*` Content-Type value, or null.
export fn multipart_boundary(content_type &String) String? {
	parsed := parse_media_type(content_type)
	if not parsed.is_ok() { return null }

	media := parsed.get()
	if not media.essence.starts_with("multipart/") { return null }

	return media.params.get("boundary").clone()
}

/*
Splits a multipart body into parts using `boundary`. Text before the first delimiter and after the
closing delimiter is ignored. Parts keep their body bytes exactly; headers are parsed as `Headers`.
A part may be only headers, or empty. A body without a closing delimiter returns `EBADMSG`.
*/
export fn parse_multipart(body &Bytes, boundary &String) List[Part]! {
	if boundary.is_empty() {
		return error(Error("MIME: invalid multipart body", kind: "EBADMSG"))
	}

	crlf := "\r\n".view_bytes()
	sections := crlf.concat(body).split(f"\r\n--{boundary}".view_bytes())
	var parts = List[Part]()

	for i in 1..sections.length() {
		section := sections[i]
		if section.starts_with("--".view_bytes()) { return ok(parts) }

		part := make_part(section)?
		parts.append(part)
	}

	return error(Error("MIME: invalid multipart body", kind: "EBADMSG"))
}

/*
Reads the parts of a multipart body from a byte stream, one at a time, for uploads too big to hold in memory.
Parts are built as `parse_multipart` builds them, and only the part being read is buffered. `max_part_bytes`
bounds one part's headers and body and fails the read with `EOVERFLOW`. A body that ends without its closing
delimiter fails with `EBADMSG`. Closing the result closes `body`.
*/
export fn multipart_parts(
	body ReadStream[Bytes], boundary &String, max_part_bytes UInt?
) ReadStream[Part] {
	return through[Bytes, Part](body, multipart_source(boundary, max_part_bytes))
}

// Encodes parts as a multipart body closed with the final delimiter. Each part's
// headers are written as given, then a blank line and the data. A boundary, header name
// or header value holding CR, LF or NUL would start a new line in the body, so it
// returns
// `EINVAL` instead.
export fn encode_multipart(parts &List[Part], boundary &String) Bytes! {
	if has_line_break(boundary) { return error(invalid_multipart()) }

	var out = BytesBuilder()

	for part in parts {
		for field in part.headers.fields {
			if has_line_break(field.name) or has_line_break(field.value) {
				return error(invalid_multipart())
			}
		}
		out.append_bytes(f"--{boundary}\r\n{part.headers.to_string()}\r\n".view_bytes())
		out.append_bytes(part.data)
		out.append_bytes("\r\n".view_bytes())
	}

	out.append_bytes(f"--{boundary}--\r\n".view_bytes())
	return ok(out.build())
}

fn has_line_break(text &String) Bool {
	return text.contains_any("\r\n\u{0}")
}

fn invalid_multipart() Error {
	return Error("MIME: invalid multipart header or boundary", kind: "EINVAL")
}

// Builds a form-data part for a field; pass `filename` to mark an upload.
export fn form_part(
	name &String, data Bytes, filename, content_type &String = ""
) Part {
	var disposition = f"form-data; name={form_value(name)}"
	if not filename.is_empty() {
		disposition = f"{disposition}; filename={form_value(filename)}"
	}

	stored_filename String? := if filename.is_empty() { null } else { filename.clone() }
	var fields = [HeaderField(name: "Content-Disposition", value: disposition)]
	if not content_type.is_empty() {
		fields.append(HeaderField(name: "Content-Type", value: content_type.clone()))
	}
	return Part(
		headers: Headers(fields: fields), name: name.clone(), filename: stored_filename,
		data: data
	)
}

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

fn make_part(section &Bytes) Part! {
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
type MultipartParts {
	delimiter, buffer Bytes
	head_bytes Bytes = Bytes([])
	pending BytesBuilder = BytesBuilder()
	pending_size UInt = 0
	in_part, done Bool = false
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

// Completes a part whose bytes were buffered in `pending` (with optional `head_bytes`).
fn var MultipartParts.finish_pending(rem &Bytes, end UInt, var out &List[Part]) Void! {
	self.pending.append_bytes(rem.view(0, end))

	if not self.head_bytes.is_empty() {
		part := make_part_with_body(self.head_bytes, self.pending.drain())

		if part.is_error() {
			self.buffer = rem.clone()
			return error(part.into_err())
		}

		self.head_bytes = "".to_bytes()
		self.pending_size = 0
		out.append(part.get())
		return ok()
	}

	drained := self.pending.drain()
	part := make_part(drained)

	if part.is_error() {
		self.pending.append_bytes(drained.view(0, self.pending_size))
		self.buffer = rem.clone()
		return error(part.into_err())
	}

	self.pending_size = 0
	out.append(part.get())
}

// Completes the part that ends at the delimiter `end` bytes into `rem`.
fn var MultipartParts.finish_part(rem &Bytes, end UInt, var out &List[Part]) Void! {
	self.check_limit(rem, self.pending_size + end)?
	if not self.head_bytes.is_empty() or self.pending_size > 0 {
		return self.finish_pending(rem, end, out)
	}

	out.append(make_part(rem.view(0, end))?)
}

fn var MultipartParts.step_loop(cur &Bytes, var out &List[Part]) Void! {
	delim_len := self.delimiter.length()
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

fn var MultipartParts.step(value Bytes, var out &List[Part]) Void! {
	if self.done { return ok() }
	if self.delimiter.length() <= 4 { return error(invalid_body()) }

	cur := self.take_input(value)
	return self.step_loop(cur, out)
}

fn var MultipartParts.finish(var out &List[Part]) Void! {
	if self.done { return ok() }
	return error(invalid_body())
}

// The source that cuts a body delimited by `boundary` into parts.
fn multipart_source(boundary &String, max_part_bytes UInt?) MultipartParts {
	return MultipartParts(
		delimiter: f"\r\n--{boundary}".to_bytes(), buffer: "\r\n".to_bytes(),
		max_part_bytes: max_part_bytes
	)
}
