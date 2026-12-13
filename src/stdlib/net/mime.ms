// ms: allow_effect std.clock.read

import (
	Bytes, BytesBuilder from "@std/bytes.ms",
	ReadStream, through from "@std/io/io.ms",

	MultipartParts, make_part from "@std/internal/http/multipart.ms",
	ascii_equal_fold from "@std/internal/text/ascii.ms",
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
		if ascii_equal_fold(field.name, name) { return field.value }
	}
	return null
}

// Returns every value for `name`, ignoring case, in order.
fn Headers.get_all(name &String) List[String] {
	return self.fields.filter(field => ascii_equal_fold(field.name, name)).map(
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
fn split_params(text &String) List[String] {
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
fn unquote(raw &String) String? {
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

fn is_token(value &String) Bool {
	if value.is_empty() { return false }
	return not value.contains_any(" \t\"(),/:;<=>?@[\\]{}")
}

// Line breaks cannot appear in a header value, so they are written as `%0D` and `%0A`,
// as browsers do for form field and file names. Without this a name carrying a line
// break would inject header lines into the part.
fn quote_value(value &String) String {
	safe := value.replace("\r", "%0D").replace("\n", "%0A")
	if is_token(safe) { return safe }

	escaped := safe.replace("\\", "\\\\").replace("\"", "\\\"")
	return f"\"{escaped}\""
}

// A form field or file name as browsers write it in Content-Disposition: always quoted,
// a quote, CR and LF as
// `%22`, `%0D` and `%0A`, everything else, a backslash included, as it is. `parse_multipart` reads it back.
fn form_value(value &String) String {
	safe := value.replace("\r", "%0D").replace("\n", "%0A").replace("\"", "%22")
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

	return media.params.get("boundary")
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
	return text.contains("\r") or text.contains("\n") or text.contains("\u{0}")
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
