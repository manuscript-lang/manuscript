import Bytes from "@std/bytes.ms"

/*
A zero-allocation byte cursor borrowing a `Bytes` buffer.
Scan methods return borrowed `&Bytes` views into the underlying input with no heap
allocation. Use `checkpoint()` and `restore()` for backtracking. Example:
`var sc = ByteScanner(src: data); word := sc.take_while(b => b != b' ')`.
*/
export type ByteScanner {
	// Borrowed input bytes; must stay valid and unmodified while the scanner is live.
	src &Bytes
	// Current zero-based byte offset inside `src`.
	pos UInt = 0
}

// Reports whether the scanner has reached the end of `src`.
fn ByteScanner.is_done() Bool {
	return self.pos >= self.src.length()
}

// Returns the number of unread bytes remaining.
fn ByteScanner.remaining() UInt {
	if self.pos >= self.src.length() { return 0 }
	return self.src.length() - self.pos
}

// Returns the byte at the current position without advancing, or `null` at EOF.
fn ByteScanner.peek() UInt8? {
	if self.pos >= self.src.length() { return null }
	return self.src[self.pos]
}

// Returns the byte `offset` bytes ahead of the current position without advancing, or
// `null` if out of range.
fn ByteScanner.peek_at(offset UInt) UInt8? {
	idx := self.pos + offset
	if idx < self.pos or idx >= self.src.length() { return null }

	return self.src[idx]
}

// Borrows all unread bytes from the current position to the end.
fn hold ByteScanner.rest() &Bytes {
	n := self.src.length()
	at := if self.pos < n { self.pos } else { n }
	return self.src.view(at, n)
}

// Advances by one byte and returns it, or returns `null` at EOF.
fn var ByteScanner.read_byte() UInt8? {
	if self.pos >= self.src.length() { return null }

	b := self.src[self.pos]
	self.pos += 1
	return b
}

// Consumes `expected` if it is at the current position and reports whether it matched.
fn var ByteScanner.eat(expected UInt8) Bool {
	if self.pos >= self.src.length() or self.src[self.pos] != expected {
		return false
	}

	self.pos += 1
	return true
}

// Consumes `prefix` if it matches the unread bytes at the current position and reports
// whether it matched.
fn var ByteScanner.eat_bytes(prefix &Bytes) Bool {
	plen := prefix.length()
	if plen == 0 { return true }
	if self.pos + plen > self.src.length() { return false }
	if self.src.view(self.pos, self.pos + plen) != prefix {
		return false
	}

	self.pos += plen
	return true
}

// Consumes the UTF-8 bytes of `prefix` if they match at the current position, with no
// allocation.
fn var ByteScanner.eat_str(prefix &String) Bool {
	return self.eat_bytes(prefix.view_bytes())
}

// Advances past every consecutive byte matching `predicate` and returns the number of
// bytes skipped.
fn var ByteScanner.skip_while(predicate fn(UInt8) Bool) UInt {
	start := self.pos
	n := self.src.length()
	while self.pos < n and predicate(self.src[self.pos]) {
		self.pos += 1
	}
	return self.pos - start
}

// Advances past every consecutive byte matching `predicate` and borrows the matched
// slice with no copy.
fn var ByteScanner.take_while(predicate fn(UInt8) Bool) &Bytes {
	start := self.pos
	n := self.src.length()
	while self.pos < n and predicate(self.src[self.pos]) {
		self.pos += 1
	}
	return self.src.view(start, self.pos)
}

// Advances up to (but not consuming) the next occurrence of `target`, or to EOF when
// absent, and borrows the spanned bytes. Uses `Bytes.index_of_byte` for fast scanning.
fn var ByteScanner.take_until_byte(target UInt8) &Bytes {
	start := self.pos
	n := self.src.length()
	if start >= n { return self.src.view(n, n) }

	found := self.src.index_of_byte(target, start)
	end := found or n
	self.pos = end
	return self.src.view(start, end)
}

// Advances by `count` bytes and borrows them, or returns `null` without moving when
// fewer than `count` bytes remain.
fn var ByteScanner.take_n(count UInt) &Bytes? {
	if count > self.remaining() { return null }

	start := self.pos
	self.pos = start + count
	return self.src.view(start, self.pos)
}

// Saves the current byte position for a later `restore()`.
fn ByteScanner.checkpoint() UInt {
	return self.pos
}

// Rewinds or moves the cursor to a previously saved `mark` (clamped to `src.length()`).
fn var ByteScanner.restore(mark UInt) Void {
	n := self.src.length()
	self.pos = if mark < n { mark } else { n }
}

/*
A zero-allocation UTF-8 text cursor borrowing a `String`.
Scan methods return borrowed `&String` views into the underlying text with no heap
allocation. Byte-level predicates should only stop on ASCII bytes (`< 128`) so sliced
views stay on UTF-8 boundaries. Example:
`var sc = TextScanner(src: text); sc.skip_ascii_ws(); tok := sc.take_while(b => b > b' ')`.
*/
export type TextScanner {
	// Borrowed UTF-8 input text; must stay valid and unmodified while the scanner is
	// live.
	src &String
	// Current zero-based UTF-8 byte offset inside `src`.
	pos UInt = 0
}

// Reports whether the scanner has reached the end of `src`.
fn TextScanner.is_done() Bool {
	return self.pos >= self.src.length()
}

// Returns the number of unread UTF-8 bytes remaining.
fn TextScanner.remaining() UInt {
	if self.pos >= self.src.length() { return 0 }
	return self.src.length() - self.pos
}

// Returns the byte at the current position without advancing, or `null` at EOF.
fn TextScanner.peek_byte() UInt8? {
	bytes := self.src.view_bytes()
	if self.pos >= bytes.length() { return null }

	return bytes[self.pos]
}

// Returns the byte `offset` bytes ahead without advancing, or `null` if out of range.
fn TextScanner.peek_byte_at(offset UInt) UInt8? {
	bytes := self.src.view_bytes()
	idx := self.pos + offset
	if idx < self.pos or idx >= bytes.length() { return null }

	return bytes[idx]
}

// Borrows all unread text from the current position to the end.
fn hold TextScanner.rest() &String {
	n := self.src.length()
	at := if self.pos < n { self.pos } else { n }
	return self.src.view(at, n)
}

// Advances by one byte and returns it, or returns `null` at EOF.
fn var TextScanner.read_byte() UInt8? {
	bytes := self.src.view_bytes()
	if self.pos >= bytes.length() { return null }

	b := bytes[self.pos]
	self.pos += 1
	return b
}

// Consumes `expected` if it is at the current byte position and reports whether it
// matched.
fn var TextScanner.eat_byte(expected UInt8) Bool {
	bytes := self.src.view_bytes()
	if self.pos >= bytes.length() or bytes[self.pos] != expected {
		return false
	}

	self.pos += 1
	return true
}

// Consumes `prefix` if it matches at the current position and reports whether it
// matched.
fn var TextScanner.eat(prefix &String) Bool {
	plen := prefix.length()
	if plen == 0 { return true }
	if self.pos + plen > self.src.length() { return false }
	if self.src.view(self.pos, self.pos + plen) != prefix {
		return false
	}

	self.pos += plen
	return true
}

// Skips ASCII spaces, tabs, carriage returns, and newlines, returning the byte count
// skipped.
fn var TextScanner.skip_ascii_ws() UInt {
	start := self.pos
	var pos = start
	bytes := self.src.view_bytes()
	n := bytes.length()

	while pos < n {
		b := bytes[pos]
		if b != b' ' and b != b'\t' and b != b'\r' and b != b'\n' { break }

		pos += 1
	}

	self.pos = pos
	return pos - start
}

// Advances past every consecutive byte matching `predicate` and returns the count
// skipped.
fn var TextScanner.skip_while(predicate fn(UInt8) Bool) UInt {
	start := self.pos
	var pos = start
	bytes := self.src.view_bytes()
	n := bytes.length()
	while pos < n and predicate(bytes[pos]) {
		pos += 1
	}
	self.pos = pos
	return pos - start
}

// Advances past every consecutive byte matching `predicate` and borrows the matched
// `&String` view with no copy.
fn var TextScanner.take_while(predicate fn(UInt8) Bool) &String {
	start := self.pos
	var pos = start
	bytes := self.src.view_bytes()
	n := bytes.length()
	while pos < n and predicate(bytes[pos]) {
		pos += 1
	}
	self.pos = pos
	return self.src.view(start, pos)
}

// Advances up to (but not consuming) the next occurrence of ASCII `target`, or to EOF,
// and borrows the spanned `&String` view.
fn var TextScanner.take_until_byte(target UInt8) &String {
	start := self.pos
	n := self.src.length()
	if start >= n { return self.src.view(n, n) }

	found := self.src.view_bytes().index_of_byte(target, start)
	end := found or n
	self.pos = end
	return self.src.view(start, end)
}

// Consumes one line up to `\n` (stripping a trailing `\r` if present) and borrows the
// line text, or returns `null` when already at EOF.
fn var TextScanner.take_line() &String? {
	n := self.src.length()
	if self.pos >= n { return null }

	start := self.pos
	found := self.src.view_bytes().index_of_byte(b'\n', start)

	if found == null {
		self.pos = n
		return self.src.view(start, n)
	}

	var end = found
	if end > start and self.src.view_bytes()[end - 1] == b'\r' {
		end -= 1
	}
	self.pos = found + 1
	return self.src.view(start, end)
}

// Saves the current byte position for a later `restore()`.
fn TextScanner.checkpoint() UInt {
	return self.pos
}

// Rewinds or moves the cursor to a previously saved `mark` (clamped to `src.length()`).
fn var TextScanner.restore(mark UInt) Void {
	n := self.src.length()
	self.pos = if mark < n { mark } else { n }
}
