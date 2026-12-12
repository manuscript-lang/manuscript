// JSON-RPC framing for the language server: `Content-Length` headers over a byte
// stream. Port of src/lsp/lsp_frame.c.
import Bytes from "@std/bytes.ms"

HEADER_END String := "\r\n\r\n"
MAX_BODY Int := 16777216

// Collects the bytes read from standard input and cuts complete frames out of them.
export type FrameReader {
	pending Bytes = Bytes()
	failed String = ""
}

// Appends `chunk` to the bytes not yet cut into a frame.
fn var FrameReader.push(chunk &Bytes) Void {
	self.pending = self.pending.concat(chunk)
}

// The value of the `Content-Length` header in `head`, or -1 when it is missing,
// repeated or not a number.
fn content_length(head &String) Int {
	var found = -1

	for line in head.split("\n") {
		colon := line.index_of(":")
		if colon == null { continue }
		if line.slice(0, colon).trim().lower() != "content-length" { continue }
		if found >= 0 { return -1 }

		value := line.slice(colon + 1, line.length()).trim()
		if value.is_empty() { return -1 }

		found = value.parse_int() or -1
		if found < 0 { return -1 }
	}

	return found
}

// The next whole message body, or `null` while more bytes are needed. A malformed
// header sets `failed`.
fn var FrameReader.next() String? {
	if self.failed != "" { return null }

	at := self.pending.index_of(HEADER_END.to_bytes())
	if at == null { return null }

	head := self.pending.view(0, at).decode_utf8() or ""
	length := content_length(head)

	if length < 0 or length > MAX_BODY {
		self.failed = "invalid Content-Length"
		return null
	}

	start := at + HEADER_END.length()
	end := start.to_int_wrapping() + length
	if self.pending.length().to_int_wrapping() < end { return null }

	body := self.pending.view(start, end.to_uint64_wrapping()).decode_utf8()
	rest := self.pending.slice(end.to_uint64_wrapping(), self.pending.length())

	if rest.is_error() {
		self.failed = "invalid Content-Length"
		return null
	}

	self.pending = rest.get()

	if body == null {
		self.failed = "invalid UTF-8 in message"
		return null
	}

	return body
}

// The framed bytes of `body`: header, blank line, then the text.
export fn frame(body &String) String {
	return f"Content-Length: {body.length()}\r\n\r\n{body}"
}
