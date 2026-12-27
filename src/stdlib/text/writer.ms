/*
A structured, indented text writer backed by a single owned `String` that grows in
place.
Use it for code generation, pretty-printing, and structured text serialization instead
of threading indentation counters and trailing newlines through every helper. Example:
`var w = TextWriter(); w.block("fn main() {", (var b) => b.line("return"))`.
*/
export type TextWriter {
	// Accumulated output buffer. Internal state: read with `text()` or `finish()`.
	out String = ""
	// Current indentation depth. Internal state.
	depth UInt = 0
	// One level of indentation (defaults to a single tab).
	step String = "\t"
	// True when the next write sits at the start of a fresh line. Internal state.
	at_line_start Bool = true
}

// Appends raw `text` without a trailing newline, emitting the current indentation first
// if the writer is at the start of a line and `text` is non-empty.
fn var TextWriter.write(text &String) Void {
	if text.is_empty() { return }

	if self.at_line_start {
		emit_indent(self)
		self.at_line_start = false
	}

	self.out += text
}

// Appends `text` (indented when non-empty) followed by `\n`. Calling `line()` with no
// argument writes a blank line with no trailing indentation whitespace.
fn var TextWriter.line(text &String = "") Void {
	if not text.is_empty() {
		if self.at_line_start {
			emit_indent(self)
		}
		self.out += text
	}

	self.out += "\n"
	self.at_line_start = true
}

// Runs `body` with indentation increased by one level, then restores the previous
// level.
fn var TextWriter.indent(body fn(var &TextWriter) Void) Void {
	self.depth += 1
	body(self)
	if self.depth > 0 { self.depth -= 1 }
}

// Writes `header` on its own line, runs `body` indented by one level, and writes
// `close` on a closing line at the outer indentation level.
fn var TextWriter.block(
	header &String,
	body fn(var &TextWriter) Void,
	close &String = "}"
) Void {
	self.line(header)
	self.depth += 1
	body(self)
	if self.depth > 0 { self.depth -= 1 }
	self.line(close)
}

// Emits each element of `items` using `emit(writer, item)`, placing `separator`
// between adjacent items.
fn var TextWriter.joined[T](
	items &List[T],
	separator &String,
	emit fn(var &TextWriter, &T) Void
) Void {
	for i in 0..items.length() {
		if i > 0 { self.write(separator) }
		emit(self, items[i])
	}
}

// Reserves capacity for at least `bytes` more output bytes in the underlying string.
fn var TextWriter.reserve(bytes UInt) Void {
	self.out.reserve(bytes)
}

// Borrows the text written so far.
fn hold TextWriter.text() &String {
	return self.out
}

// Returns the byte length written so far.
fn TextWriter.length() UInt {
	return self.out.length()
}

// Reports whether nothing has been written yet.
fn TextWriter.is_empty() Bool {
	return self.out.is_empty()
}

// Clears the buffer and resets indentation to zero.
fn var TextWriter.clear() Void {
	self.out = ""
	self.depth = 0
	self.at_line_start = true
}

// Consumes the writer and returns the accumulated `String` without copying.
fn move TextWriter.finish() String {
	return self.out
}

fn emit_indent(var w &TextWriter) Void {
	for _i in 0..w.depth {
		w.out += w.step
	}
}
