import (
	Bytes, BytesBuilder from "@std/bytes.ms",
	base64_decode, latin1_decode from "@std/data/encoding.ms",
	Headers, parse_headers from "@std/net/mime.ms",
)

/*
Internet mail messages (RFC 5322): addresses, address lists, and message parsing.
`parse_address("Ada <ada@example.com>")` gives name and address; `parse_message` splits a raw
message into `Headers` and body; `decode_words` decodes RFC 2047 encoded words in header text.

<!-- manuscript-example: {"mode":"fragment","given":["raw String"]} -->
```manuscript
import parse_address, parse_message from "@std/net/mail.ms"
sender := parse_address("Ada Lovelace <ada@example.com>")?
print(sender.name)              // "Ada Lovelace"
mail := parse_message(raw)?
print(mail.headers.get("Subject") or "")
```
*/

// A mailbox: optional display name and the `local@domain` address.
export type Address {
	// The `local@domain` address without angle brackets.
	address String
	// Display name with quotes removed; null when none was given.
	name String?
}

// Formats as `Name <addr>`, quoting the name when it contains special characters, or as
// the bare address when there is no name.
fn Address.to_string() String {
	name := self.name
	if name == null or name.is_empty() { return self.address.clone() }

	if name.contains_any("()<>[]:;@\\,.\"") {
		escaped := name.replace("\\", "\\\\").replace("\"", "\\\"")
		return f"\"{escaped}\" <{self.address}>"
	}

	return f"{name} <{self.address}>"
}

// A parsed message: header fields and the body after the first blank line.
export type Message {
	// Header block with folded lines joined.
	headers Headers
	// Body text exactly as written after the blank line, with line endings kept.
	body String
}

fn mail_error(message &String) Error {
	return Error(message.clone(), kind: "EBADMSG")
}

// Parses one mailbox: `addr`, `<addr>`, `Name <addr>` or `"Quoted, Name" <addr>`.
// Encoded words in the name are decoded. Comments are not supported. Text that is not
// a valid mailbox returns `EBADMSG`.
export fn parse_address(text &String) Address! {
	trimmed := text.trim()
	if trimmed.is_empty() { return error(mail_error("mail: invalid address")) }

	var name = ""
	var address = trimmed.clone()
	open := trimmed.last_index_of("<")

	if open != null {
		if not trimmed.ends_with(">") {
			return error(mail_error("mail: invalid address"))
		}

		name = trimmed.view(0, open).trim().clone()
		address = trimmed.view(open + 1, trimmed.length() - 1).trim().clone()
	} else if trimmed.contains(">") {
		return error(mail_error("mail: invalid address"))
	}

	if name.starts_with("\"") {
		unquoted := unquote_display_name(name)
		if unquoted == null {
			return error(mail_error("mail: invalid address"))
		}

		name = unquoted
	} else if name.contains("\"") {
		return error(mail_error("mail: invalid address"))
	}

	if not valid_address(address) {
		return error(mail_error("mail: invalid address"))
	}

	return ok(Address(
		name: if name.is_empty() { null } else { decode_words(name) }, address: address
	))
}

fn unquote_display_name(raw &String) String? {
	bytes := raw.view_bytes()
	n := bytes.length()
	if n < 2 or bytes[0] != b'"' { return null }

	var out = BytesBuilder()
	var i UInt = 1
	var closed = false

	while i < n {
		b := bytes[i]

		if b == b'\\' {
			if i + 1 >= n { return null }

			out.append(bytes[i + 1])
			i += 2
			continue
		}

		if b == b'"' {
			closed = i + 1 == n
			break
		}

		out.append(b)
		i += 1
	}

	if not closed { return null }

	return out.build().decode_utf8()
}

fn valid_address(address &String) Bool {
	at := address.last_index_of("@")
	if at == null { return false }

	local := address.view(0, at)
	domain := address.view((at) + 1, address.length())
	if local.is_empty() or domain.is_empty() { return false }

	return not address.contains_any(" \t<>,;")
}

// The comma-separated pieces of an address list, split outside quotes and angle
// brackets.
type AddressSplit {
	pieces List[String] = []
	current String = ""
	quoted, escaped Bool = false
	depth Int = 0
}

// Follows quotes and angle brackets: a comma inside either does not split.
fn var AddressSplit.track(c &String) Void {
	if c == "\"" { self.quoted = not self.quoted }
	if not self.quoted and c == "<" { self.depth += 1 }
	if not self.quoted and c == ">" { self.depth -= 1 }
}

// Reads the next character of the list.
fn var AddressSplit.step(c &String) Void {
	if self.escaped {
		self.escaped = false
		self.current += c
		return
	}

	if self.quoted and c == "\\" {
		self.escaped = true
		self.current += c
		return
	}

	self.track(c)

	if c == "," and not self.quoted and self.depth == 0 {
		self.pieces.append(self.current.clone())
		self.current = ""
	} else {
		self.current += c
	}
}

// Parses a comma-separated address list, honoring quoted names and angle brackets.
// Empty items (a trailing comma) are skipped, and empty text gives an empty list. An
// invalid item returns `EBADMSG`.
export fn parse_address_list(text &String) List[Address]! {
	var split = AddressSplit()
	for c in text.chars() {
		split.step(c)
	}
	split.pieces.append(split.current.clone())

	var out = List[Address]()

	for piece in split.pieces {
		if piece.trim().is_empty() { continue }

		out.append(parse_address(piece)?)
	}

	return ok(out)
}

// Where the headers of a message end: the start of the first blank line (`null` when
// there is none) and the start of the body after it.
type HeaderEnd {
	next UInt
	at UInt?
}

// The first blank line ends the headers, whatever line ending each line uses, so a body
// is never taken for header text after a mix of `\n` and `\r\n`.
fn header_end(data &Bytes) HeaderEnd {
	size := data.length()
	var line UInt = 0

	while line < size {
		stop := data.index_of_byte(b'\n', line) or size
		var text_end = stop
		if text_end > line and data.get(text_end - 1) == b'\r' { text_end -= 1 }

		if text_end == line {
			var next = size
			if stop < size { next = stop + 1 }
			return HeaderEnd(next: next, at: line)
		}

		line = stop + 1
	}

	return HeaderEnd(next: size, at: null)
}

// Splits a raw message at the first blank line into headers and body. Both CRLF and LF
// line endings are accepted; a message without a blank line has an empty body. Empty
// text or an invalid header block returns `EBADMSG`.
export fn parse_message(raw &String) Message! {
	if raw.trim().is_empty() { return error(mail_error("mail: invalid message")) }

	end := header_end(raw.view_bytes())
	split := end.at
	var head = raw.clone()
	var body = ""

	if split != null {
		head = raw.view(0, split).clone()
		body = raw.view(end.next, raw.length()).clone()
	}

	headers := parse_headers(head).map_error(
		(err) => mail_error("mail: invalid message")
	)?
	return ok(Message(headers: headers, body: body))
}

// The decoded word at the fields after `index`, or null when they are not a word.
fn encoded_word(fields &List[String], index UInt) String? {
	if index + 4 >= fields.length() or not fields[index + 4].starts_with("=") {
		return null
	}
	return decode_word(fields[index + 1], fields[index + 2], fields[index + 3])
}

// The text decoded so far while scanning the `?`-separated fields of a header.
type WordScan {
	seg String
	out, head String = ""
	previous_encoded Bool = false
	index UInt = 0
}

// Whether the segment is plain text: the last field, or one that does not end a word
// start with `=`.
fn WordScan.is_plain(fields &List[String]) Bool {
	return self.index == fields.length() - 1 or not self.seg.ends_with("=")
}

// Takes a plain segment; true after the last field.
fn var WordScan.take_plain(fields &List[String]) Bool {
	self.head += self.seg
	if self.index == fields.length() - 1 { return true }

	self.head += "?"
	self.index += 1
	self.seg = fields[self.index].clone()
	return false
}

// Takes a segment that ends in `=`: an encoded word when the next fields form one,
// else the `=?` as written.
fn var WordScan.take_word(fields &List[String]) Void {
	self.head += self.seg.view(0, self.seg.length() - 1)

	literal := self.head
	self.head = ""

	decoded := encoded_word(fields, self.index)

	if decoded == null {
		self.out += literal
		self.out += "=?"
		self.previous_encoded = false
		self.index += 1
		self.seg = fields[self.index].clone()
		return
	}

	// Whitespace between two adjacent encoded words is dropped.
	if not (self.previous_encoded and literal.trim().is_empty()) {
		self.out += literal
	}
	self.out += decoded
	self.previous_encoded = true
	self.seg = fields[self.index + 4].view(1, fields[self.index + 4].length()).clone()
	self.index += 4
}

// Decodes RFC 2047 encoded words (`=?utf-8?B?...?=` and `=?utf-8?Q?...?=`) in header
// text. Only UTF-8, US-ASCII and ISO-8859-1 charsets are decoded; any other word is
// left as written.
export fn decode_words(text &String) String {
	if not text.contains("=?") { return text.clone() }

	// Splitting at `?` once keeps decoding linear. A word starts where a field ends in
	// `=` and takes the next three fields (charset, encoding, payload); the field after
	// them must start with the closing `=`.
	fields := text.split("?")
	var scan = WordScan(seg: fields[0].clone())

	while true {
		if scan.is_plain(fields) {
			if scan.take_plain(fields) { break }
		} else {
			scan.take_word(fields)
		}
	}

	return scan.out + scan.head
}

fn decode_word(charset, encoding, payload &String) String? {
	set := charset.lower()
	kind := encoding.upper()
	var bytes = "".to_bytes()

	if kind == "B" {
		decoded := base64_decode(payload)
		if decoded.is_error() { return null }

		bytes = decoded.get()
	} else if kind == "Q" {
		bytes = q_decode(payload)
	} else {
		return null
	}

	if set == "utf-8" or set == "us-ascii" { return bytes.decode_utf8() }
	if set == "iso-8859-1" or set == "latin1" { return latin1_decode(bytes) }

	return null
}

fn hex_nibble(ch &String) UInt? {
	if ch.length() != 1 { return null }

	b := ch.view_bytes().get(0)
	if b >= b'0' and b <= b'9' { return (b - b'0').to_uint64() }
	if b >= b'A' and b <= b'F' { return (b - b'A' + 10).to_uint64() }
	if b >= b'a' and b <= b'f' { return (b - b'a' + 10).to_uint64() }

	return null
}

fn q_decode(payload &String) Bytes {
	var out = BytesBuilder()
	chars := payload.chars()
	var i UInt = 0

	while i < chars.length() {
		c := chars[i]

		if c == "_" {
			out.append(b' ')
		} else if c == "=" and i + 2 < chars.length() {
			hi := hex_nibble(chars[i + 1])
			lo := hex_nibble(chars[i + 2])

			if hi != null and lo != null {
				out.append((hi * 16 + lo).to_uint8_wrapping())
				i += 2
			} else {
				out.append(b'=')
			}
		} else {
			out.extend(c.view_bytes().values())
		}

		i += 1
	}

	return out.build()
}
