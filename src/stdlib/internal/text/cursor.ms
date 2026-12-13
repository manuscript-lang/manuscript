import (
	Bytes from "@std/bytes.ms",

	ascii_space from "@std/internal/text/ascii.ms",
)

// Zero-copy cursor over borrowed bytes shared by text parsers.
export type ByteCursor {
	raw &Bytes
	at UInt = 0
}

fn ByteCursor.done() Bool {
	return self.at >= self.raw.length()
}

fn ByteCursor.remaining() UInt {
	return self.raw.length() - self.at
}

fn ByteCursor.peek() UInt8? {
	if self.at >= self.raw.length() { return null }
	return self.raw.get(self.at)
}

fn ByteCursor.peek_at(offset UInt) UInt8? {
	pos := self.at + offset
	if pos >= self.raw.length() { return null }

	return self.raw.get(pos)
}

fn var ByteCursor.next() UInt8? {
	if self.at >= self.raw.length() { return null }

	b := self.raw.get(self.at)
	self.at += 1
	return b
}

fn var ByteCursor.eat(b UInt8) Bool {
	if self.at >= self.raw.length() or self.raw.get(self.at) != b { return false }

	self.at += 1
	return true
}

fn var ByteCursor.skip_ascii_space() Void {
	n := self.raw.length()
	while self.at < n and ascii_space(self.raw.get(self.at).to_int()) {
		self.at += 1
	}
}

fn var ByteCursor.skip_blanks() Void {
	n := self.raw.length()

	while self.at < n {
		b := self.raw.get(self.at)
		if b != b' ' and b != b'\t' { break }

		self.at += 1
	}
}

fn var ByteCursor.skip_digits() Void {
	n := self.raw.length()

	while self.at < n {
		b := self.raw.get(self.at)
		if b < b'0' or b > b'9' { break }

		self.at += 1
	}
}

fn var ByteCursor.skip_until_byte(stop UInt8) UInt {
	start := self.at
	self.at = self.raw.index_of_byte(stop, self.at) or self.raw.length()
	return start
}
