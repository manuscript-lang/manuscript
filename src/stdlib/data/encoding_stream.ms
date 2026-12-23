import (
	Bytes, join from "@std/bytes.ms",
	base64_decode, base64_encode, hex_decode, hex_encode from "@std/data/encoding.ms",
	ReadStream, through from "@std/io/io.ms",

	invalid_data from "@std/internal/runtime/errors.ms",
)

// Stream steps for `@std/data/encoding.ms`, in their own module because the streams
// depend on `@std/bytes.ms`, which `encoding.ms` must not import. Each step carries
// only the few bytes or characters that do not yet fill a group.

// Encodes bytes in groups of three, so a chunk boundary never splits a Base64 group.
type Base64Encoding {
	url_safe Bool
	tail Bytes
}

fn var Base64Encoding.step(value Bytes, var out &List[String]) Void! {
	data := self.tail.concat(value)
	whole := data.length() - data.length() % 3
	self.tail = data.slice(whole, data.length())?
	if whole == 0 { return ok() }

	out.append(base64_encode(data.view(0, whole), self.url_safe))
}

fn var Base64Encoding.finish(var out &List[String]) Void! {
	if self.tail.is_empty() { return ok() }

	last := self.tail.clone()
	self.tail = join([])
	out.append(base64_encode(last, self.url_safe))
}

// Encodes a byte stream as Base64 text chunks that concatenate to the whole encoding,
// with padding at the end. Set `url_safe: true` for the URL-safe alphabet. Closing the
// result closes `input`.
export fn base64_encoded(
	input ReadStream[Bytes], url_safe Bool = false
) ReadStream[String] {
	return through[Bytes, String](
		input, Base64Encoding(url_safe: url_safe, tail: join([]))
	)
}

// Decodes Base64 text in groups of four characters, so a chunk boundary never splits a
// group.
type Base64Decoding {
	url_safe Bool
	tail Bytes
	ended Bool = false
}

fn var Base64Decoding.step(value String, var out &List[Bytes]) Void! {
	if self.ended and not value.is_empty() {
		return error(invalid_data())
	}

	raw := self.tail.concat(value.view_bytes())
	whole := raw.length() - raw.length() % 4
	self.tail = raw.slice(whole, raw.length())?
	if whole == 0 { return ok() }

	part := raw.slice(0, whole)?.decode_utf8()

	if part == null {
		self.tail = Bytes()
		return error(invalid_data())
	}

	decoded := base64_decode(part, self.url_safe)?

	// Every complete group decodes to three bytes unless the last group has
	// padding.
	if decoded.length() != whole / 4 * 3 {
		self.ended = true

		if not self.tail.is_empty() {
			self.tail = Bytes()
			return error(invalid_data())
		}
	}

	out.append(decoded)
}

fn var Base64Decoding.finish(var out &List[Bytes]) Void! {
	last := self.tail
	self.tail = Bytes()
	if last.is_empty() { return ok() }

	chunk := last.decode_utf8()
	if chunk == null { return error(invalid_data()) }

	out.append(base64_decode(chunk, self.url_safe)?)
}

// Decodes Base64 text chunks into bytes. Malformed text fails the read with `EBADMSG`;
// text that ends inside a group fails at the end of the stream. Closing the result
// closes `input`.
export fn base64_decoded(
	input ReadStream[String], url_safe Bool = false
) ReadStream[Bytes] {
	return through[String, Bytes](
		input, Base64Decoding(url_safe: url_safe, tail: Bytes())
	)
}

type HexEncoding {
	unused Int
}

fn var HexEncoding.step(value Bytes, var out &List[String]) Void! {
	out.append(hex_encode(value))
}

fn var HexEncoding.finish(var out &List[String]) Void! {
	return ok()
}

// Encodes a byte stream as lowercase hexadecimal text chunks. Closing the result closes
// `input`.
export fn hex_encoded(input ReadStream[Bytes]) ReadStream[String] {
	return through[Bytes, String](input, HexEncoding(0))
}

// Decodes hexadecimal text in pairs, so a chunk boundary never splits a byte.
type HexDecoding {
	tail Bytes
}

fn var HexDecoding.step(value String, var out &List[Bytes]) Void! {
	raw := self.tail.concat(value.view_bytes())
	whole := raw.length() - raw.length() % 2
	self.tail = raw.slice(whole, raw.length())?
	if whole == 0 { return ok() }

	chunk := raw.slice(0, whole)?.decode_utf8()
	if chunk == null { return error(invalid_data()) }

	out.append(hex_decode(chunk)?)
}

fn var HexDecoding.finish(var out &List[Bytes]) Void! {
	last := self.tail
	self.tail = Bytes()
	if last.is_empty() { return ok() }

	chunk := last.decode_utf8()
	if chunk == null { return error(invalid_data()) }

	out.append(hex_decode(chunk)?)
}

// Decodes hexadecimal text chunks into bytes. Malformed text, or text that ends inside
// a pair, fails the read with `EBADMSG`. Closing the result closes `input`.
export fn hex_decoded(input ReadStream[String]) ReadStream[Bytes] {
	return through[String, Bytes](input, HexDecoding(tail: Bytes()))
}
