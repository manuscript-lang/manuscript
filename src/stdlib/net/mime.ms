// ms: allow_effect std.clock.read

import (
	Bytes, BytesBuilder from "@std/bytes.ms",
	ReadStream, through from "@std/io/io.ms",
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
fn hold Headers.get(name String) &String? {
	wanted := name.lower()
	for field in self.fields {
		if field.name.lower() == wanted { return field.value }
	}
	return null
}

// Returns every value for `name`, ignoring case, in order.
fn Headers.get_all(name String) List[String] {
	wanted := name.lower()
	return self.fields.filter(field => field.name.lower() == wanted).map(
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
	// Form field name from `Content-Disposition`, or empty text.
	name String = ""
	// Uploaded file name from `Content-Disposition`, or empty text.
	filename String = ""
}

// Returns the media type for a file extension, with or without the leading dot and in
// any case, or null when unknown. Text types include `charset=utf-8`, as in
// `text/html; charset=utf-8`.
export fn media_type_for_extension(extension String) String? {
	lowered := extension.lower()
	key := lowered.cut_prefix(".") or lowered

	match key {
		"html" => return "text/html; charset=utf-8"
		"htm" => return "text/html; charset=utf-8"
		"css" => return "text/css; charset=utf-8"
		"js" => return "text/javascript; charset=utf-8"
		"mjs" => return "text/javascript; charset=utf-8"
		"txt" => return "text/plain; charset=utf-8"
		"csv" => return "text/csv; charset=utf-8"
		"md" => return "text/markdown; charset=utf-8"
		"xml" => return "text/xml; charset=utf-8"
		"json" => return "application/json"
		"pdf" => return "application/pdf"
		"zip" => return "application/zip"
		"gz" => return "application/gzip"
		"tar" => return "application/x-tar"
		"wasm" => return "application/wasm"
		"toml" => return "application/toml"
		"yaml" => return "application/yaml"
		"yml" => return "application/yaml"
		"png" => return "image/png"
		"jpg" => return "image/jpeg"
		"jpeg" => return "image/jpeg"
		"gif" => return "image/gif"
		"webp" => return "image/webp"
		"svg" => return "image/svg+xml"
		"ico" => return "image/x-icon"
		"mp3" => return "audio/mpeg"
		"wav" => return "audio/wav"
		"mp4" => return "video/mp4"
		"webm" => return "video/webm"
		"woff" => return "font/woff"
		"woff2" => return "font/woff2"
		"ttf" => return "font/ttf"
		_ => return null
	}
}

// Returns the first extension, with its dot, registered for a media type (parameters
// ignored), or null.
export fn extension_for_media_type(media_type String) String? {
	wanted := media_type.split(";")[0].trim().lower()

	match wanted {
		"text/html" => return ".html"
		"text/css" => return ".css"
		"text/javascript" => return ".js"
		"text/plain" => return ".txt"
		"text/csv" => return ".csv"
		"text/markdown" => return ".md"
		"text/xml" => return ".xml"
		"application/json" => return ".json"
		"application/pdf" => return ".pdf"
		"application/zip" => return ".zip"
		"application/gzip" => return ".gz"
		"application/x-tar" => return ".tar"
		"application/wasm" => return ".wasm"
		"application/toml" => return ".toml"
		"application/yaml" => return ".yaml"
		"image/png" => return ".png"
		"image/jpeg" => return ".jpg"
		"image/gif" => return ".gif"
		"image/webp" => return ".webp"
		"image/svg+xml" => return ".svg"
		"image/x-icon" => return ".ico"
		"audio/mpeg" => return ".mp3"
		"audio/wav" => return ".wav"
		"video/mp4" => return ".mp4"
		"video/webm" => return ".webm"
		"font/woff" => return ".woff"
		"font/woff2" => return ".woff2"
		"font/ttf" => return ".ttf"
		_ => return null
	}
}

// Parses `type/subtype; name=value; name="quoted value"`. Names and the essence are
// lower-cased. A missing slash, an empty part, a parameter without `=`, or an
// unterminated quote returns `EBADMSG`.
export fn parse_media_type(text String) MediaType! {
	pieces := split_params(text)
	essence := pieces[0].trim().lower()
	parts := essence.split("/")
	if (
		parts.length() != 2 or parts[0].is_empty() or parts[1].is_empty()
		or essence.contains(" ")
	) {
		return error(Error("MIME: invalid media type", kind: "EBADMSG"))
	}

	var params = Map[String, String]()

	for i in 1..pieces.length() {
		piece := pieces[i].trim()
		if piece.is_empty() { continue }

		at := piece.index_of("=")
		if at == null {
			return error(Error("MIME: invalid media type", kind: "EBADMSG"))
		}

		name := piece.view(0, at).trim().lower()
		raw := piece.view((at) + 1, piece.length()).trim()
		if name.is_empty() {
			return error(Error("MIME: invalid media type", kind: "EBADMSG"))
		}

		value := unquote(raw)
		if value == null {
			return error(Error("MIME: invalid media type", kind: "EBADMSG"))
		}

		params.add(name, value)
	}

	return ok(MediaType(essence: essence, params: params))
}

// Splits on `;` outside double quotes.
fn split_params(text String) List[String] {
	var pieces = List[String]()
	var current = ""
	var quoted = false
	var escaped = false

	for c in text.chars() {
		if escaped {
			current += c
			escaped = false
		} else if quoted and c == "\\" {
			current += c
			escaped = true
		} else if c == "\"" {
			current += c
			quoted = not quoted
		} else if c == ";" and not quoted {
			pieces.append(current)
			current = ""
		} else {
			current += c
		}
	}

	pieces.append(current)
	return pieces
}

// Returns the unquoted value, or null unless an unescaped quote closes it at the very
// end.
fn unquote(raw String) String? {
	if not raw.starts_with("\"") { return raw.clone() }

	var out = ""
	var escaped = false
	var closed = false

	for c in raw.view(1, raw.length()).chars() {
		if closed { return null }

		if escaped {
			out += c
			escaped = false
		} else if c == "\\" {
			escaped = true
		} else if c == "\"" {
			closed = true
		} else {
			out += c
		}
	}

	if not closed { return null }

	return out
}

fn is_token(value String) Bool {
	if value.is_empty() { return false }
	return not value.contains_any(" \t\"(),/:;<=>?@[\\]{}")
}

// Line breaks cannot appear in a header value, so they are written as `%0D` and `%0A`,
// as browsers do for form field and file names. Without this a name carrying a line
// break would inject header lines into the part.
fn quote_value(value String) String {
	safe := value.replace("\r", "%0D").replace("\n", "%0A")
	if is_token(safe) { return safe }

	escaped := safe.replace("\\", "\\\\").replace("\"", "\\\"")
	return f"\"{escaped}\""
}

// The parameters of a part's Content-Disposition, read as browsers write them (the HTML
// multipart/form-data encoding): a quoted value takes every character literally, a
// backslash included, so `C:\x\y.txt` survives, and ends at the first quote followed by
// `;` or the end of the header. Browsers escape a quote in a name as `%22`, so no quote
// inside a value precedes a `;`. Names are lower-cased and the first of a repeated name
// wins.
fn disposition_params(text String) Map[String, String] {
	cs := text.chars()
	var params = Map[String, String]()
	count := cs.length()
	var at UInt = 0
	while at < count and cs[at] != ";" { at += 1 }

	while at < count {
		at += 1

		var name = ""

		while at < count and cs[at] != "=" and cs[at] != ";" {
			name += cs[at]
			at += 1
		}

		if at >= count or cs[at] == ";" { continue }

		at += 1
		while at < count and (cs[at] == " " or cs[at] == "\t") { at += 1 }

		var value = ""

		if at < count and cs[at] == "\"" {
			at += 1

			var closed = false

			while at < count and not closed {
				var end = at + 1
				while end < count and (cs[end] == " " or cs[end] == "\t") { end += 1 }

				if cs[at] == "\"" and (end >= count or cs[end] == ";") {
					closed = true
					at = end
				} else {
					value += cs[at]
					at += 1
				}
			}
		} else {
			while at < count and cs[at] != ";" {
				value += cs[at]
				at += 1
			}

			value = value.trim().clone()
		}

		key := name.trim().lower()
		if not key.is_empty() and params.get(key) == null {
			params.add(key, value)
		}
	}

	return params
}

// A form field or file name as browsers write it in Content-Disposition: always quoted,
// a quote, CR and LF as
// `%22`, `%0D` and `%0A`, everything else, a backslash included, as it is. `disposition_params` reads it back.
fn form_value(value String) String {
	safe := value.replace("\r", "%0D").replace("\n", "%0A").replace("\"", "%22")
	return f"\"{safe}\""
}

// Parses a header block (up to the first blank line). Continuation lines starting with
// space or tab join the previous value with one space. A line without a colon, or a
// fold before any field, returns `EBADMSG`.
export fn parse_headers(text String) Headers! {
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
export fn multipart_boundary(content_type String) String? {
	parsed := parse_media_type(content_type)
	if not parsed.is_ok() { return null }

	media := parsed.get()
	if not media.essence.starts_with("multipart/") { return null }

	return media.params.get("boundary")
}

// Returns the byte offset where a part's body begins once the blank line after its
// headers has arrived, or null if more bytes are needed.
fn find_part_data_start(section Bytes) UInt? {
	crlf := "\r\n".view_bytes()
	var padding UInt = 0

	while padding < section.length() {
		byte := section.get(padding)
		if byte != 32 and byte != 9 { break }

		padding += 1
	}

	framed := section.view(padding, section.length())
	if framed.length() < 2 or not framed.starts_with(crlf) { return null }

	inner := framed.view(2, framed.length())
	if inner.starts_with(crlf) { return padding + 4 }

	blank := inner.index_of("\r\n\r\n".view_bytes())
	if blank == null { return null }

	return padding + 2 + blank + 4
}

// Builds one part from the bytes after a delimiter line's boundary: optional SP/HT, a
// CRLF, headers, a blank line and the body. When `body` is non-null, `section` holds
// only the header block and `body` is moved directly into `Part.data`.
fn make_part_with_body(section Bytes, move body Bytes?) Part! {
	crlf := "\r\n".view_bytes()

	// RFC 2046 permits transport-added SP/HT before this delimiter line's CRLF.
	var padding UInt = 0

	while padding < section.length() {
		byte := section.get(padding)
		if byte != 32 and byte != 9 { break }

		padding += 1
	}

	framed := section.view(padding, section.length())

	// The next delimiter right after this one's line: a part with no headers and no
	// body.
	if framed.is_empty() and body == null { return ok(Part(data: "".to_bytes())) }
	if not framed.starts_with(crlf) {
		return error(Error("MIME: invalid multipart body", kind: "EBADMSG"))
	}

	inner := framed.view(2, framed.length())
	var blank UInt? = 0
	if not inner.starts_with(crlf) { blank = inner.index_of("\r\n\r\n".view_bytes()) }

	// Without a blank line the section is only headers (RFC 2046 makes the blank line
	// and body optional): the last header line's break is the delimiter's own.
	var header_end = inner.length()
	var data_start = inner.length()

	if blank != null {
		header_end = blank or 0
		data_start = header_end + 4
		if header_end == 0 { data_start = 2 }
	}

	header_text := inner.decode_utf8_range(0, header_end)
	if header_text == null {
		return error(Error("MIME: invalid multipart body", kind: "EBADMSG"))
	}

	headers := parse_headers(header_text)?
	data := body or inner.view(data_start, inner.length()).clone()
	var part = Part(headers: headers, data: data)
	disposition := part.headers.get("Content-Disposition")

	if disposition != null {
		params := disposition_params(disposition)
		part.name = params.get_or("name", "").clone()
		part.filename = params.get_or("filename", "").clone()
	}

	return ok(part)
}

fn make_part(section Bytes) Part! {
	return make_part_with_body(section, null)
}

/*
Splits a multipart body into parts using `boundary`. Text before the first delimiter and after the
closing delimiter is ignored. Parts keep their body bytes exactly; headers are parsed as `Headers`.
A part may be only headers, or empty. A body without a closing delimiter returns `EBADMSG`.
*/
export fn parse_multipart(body Bytes, boundary String) List[Part]! {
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

// Cuts a byte stream at delimiter lines, buffering one part at a time. Confirmed bytes
// go into `pending`; only a delimiter-overlap suffix stays in `buffer` between chunks.
// Once a multi-chunk part's blank line is seen, its header block stays in `head_bytes`
// and `pending` holds only body bytes so finishing the part moves the body directly.
// `in_part` is false until the first delimiter has passed; `done` after the closing delimiter.
type MultipartParts {
	delimiter, buffer, head_bytes Bytes
	pending BytesBuilder
	pending_size UInt
	in_part, done Bool
	max_part_bytes UInt?
}

fn var MultipartParts.step(move value Bytes, var out List[Part]) Void! {
	if self.done { return ok() }

	delim_len := self.delimiter.length()
	var cur = "".to_bytes()

	if (
		self.in_part and self.pending_size > 0 and not self.buffer.is_empty()
		and value.length() >= delim_len
	) {
		// Check only the narrow overlap seam between `self.buffer` and `value`; when
		// the delimiter does not cross the seam we avoid concatenating the incoming
		// chunk.
		seam := self.buffer.concat(value.view(0, delim_len - 1))

		if seam.index_of(self.delimiter) == null {
			self.pending.append_bytes(self.buffer)
			self.pending_size += self.buffer.length()
			self.buffer = "".to_bytes()
			cur = value
		} else {
			cur = self.buffer.concat(value)
			self.buffer = "".to_bytes()
		}
	} else if self.buffer.is_empty() {
		cur = value
	} else {
		cur = self.buffer.concat(value)
		self.buffer = "".to_bytes()
	}

	var pos UInt = 0
	total := cur.length()

	while true {
		rem := cur.view(pos, total)

		if (
			self.in_part and self.pending_size == 0 and rem.length() >= 2
			and rem.starts_with("--".view_bytes())
		) {
			self.done = true
			break
		}

		if self.in_part and rem.length() < 2 {
			self.buffer = rem.clone()
			break
		}

		at := rem.index_of(self.delimiter)

		if at == null {
			if not self.in_part {
				// Preamble text is ignored; keep only a tail that could start the
				// delimiter.
				keep := delim_len - 1
				size := rem.length()
				self.buffer = if size > keep {
					rem.view(size - keep, size).clone()
				} else {
					rem.clone()
				}
				break
			}

			limit := self.max_part_bytes

			if limit != null {
				held := self.pending_size + rem.length()

				if held > delim_len and held - delim_len > limit {
					self.buffer = rem.clone()
					return error(Error("MIME: limit exceeded", kind: "EOVERFLOW"))
				}
			}

			// Only the trailing delimiter-length minus one bytes can match a future
			// chunk.
			var stop UInt = 0
			if rem.length() + 1 > delim_len { stop = rem.length() + 1 - delim_len }

			if stop > 0 {
				if self.head_bytes.is_empty() and self.pending_size == 0 {
					data_start := find_part_data_start(rem.view(0, stop)) or 0

					if data_start > 0 {
						self.head_bytes = rem.view(0, data_start).clone()
						self.pending.append_bytes(rem.view(data_start, stop))
						self.pending_size += stop
					} else {
						self.pending.append_bytes(rem.view(0, stop))
						self.pending_size += stop
					}
				} else {
					self.pending.append_bytes(rem.view(0, stop))
					self.pending_size += stop
				}

				self.buffer = rem.view(stop, rem.length()).clone()
			} else {
				self.buffer = rem.clone()
			}

			break
		}

		end := at

		if self.in_part {
			limit := self.max_part_bytes

			if limit != null {
				if self.pending_size + end > limit {
					self.buffer = rem.clone()
					return error(Error("MIME: limit exceeded", kind: "EOVERFLOW"))
				}
			}

			if not self.head_bytes.is_empty() {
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
			} else if self.pending_size == 0 {
				out.append(make_part(rem.view(0, end))?)
			} else {
				self.pending.append_bytes(rem.view(0, end))

				section := self.pending.drain()
				part := make_part(section)

				if part.is_error() {
					// A caller may read again after a failed step; preserve its
					// held bytes.
					self.pending.append_bytes(section.view(0, self.pending_size))
					self.buffer = rem.clone()
					return error(part.err().clone())
				}

				self.pending_size = 0
				out.append(part.get())
			}
		}

		pos += end + delim_len
		self.in_part = true
	}
}

fn var MultipartParts.finish(var out List[Part]) Void! {
	if self.done { return ok() }
	return error(Error("MIME: invalid multipart body", kind: "EBADMSG"))
}

/*
Reads the parts of a multipart body from a byte stream, one at a time, for uploads too big to hold in memory.
Parts are built as `parse_multipart` builds them, and only the part being read is buffered. `max_part_bytes`
bounds one part's headers and body and fails the read with `EOVERFLOW`. A body that ends without its closing
delimiter fails with `EBADMSG`. Closing the result closes `body`.
*/
export fn multipart_parts(
	move body ReadStream[Bytes], boundary String, max_part_bytes UInt? = null
) ReadStream[Part] {
	return through[Bytes, Part](
		body,
		MultipartParts(
			delimiter: f"\r\n--{boundary}".to_bytes(), max_part_bytes: max_part_bytes,
			buffer: "\r\n".to_bytes(), head_bytes: "".to_bytes(),
			pending: BytesBuilder(), pending_size: 0, in_part: false, done: false
		),
	)
}

// Encodes parts as a multipart body closed with the final delimiter. Each part's
// headers are written as given, then a blank line and the data. A boundary, header name
// or header value holding CR, LF or NUL would start a new line in the body, so it
// returns
// `EINVAL` instead.
export fn encode_multipart(parts List[Part], boundary String) Bytes! {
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

fn has_line_break(text String) Bool {
	return text.contains("\r") or text.contains("\n") or text.contains("\u{0}")
}

fn invalid_multipart() Error {
	return Error("MIME: invalid multipart header or boundary", kind: "EINVAL")
}

// Builds a form-data part for a field; pass `filename` to mark an upload.
export fn form_part(
	name String, move data Bytes, filename, content_type String = ""
) Part {
	var disposition = f"form-data; name={form_value(name)}"
	if not filename.is_empty() {
		disposition = f"{disposition}; filename={form_value(filename)}"
	}

	var fields = [HeaderField(name: "Content-Disposition", value: disposition)]
	if not content_type.is_empty() {
		fields.append(HeaderField(name: "Content-Type", value: content_type.clone()))
	}
	return Part(
		headers: Headers(fields: fields), name: name.clone(),
		filename: filename.clone(), data: data
	)
}
