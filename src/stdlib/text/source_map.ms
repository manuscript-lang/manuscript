/*
One-based line and column coordinates inside a source file.
`column` counts 1-based byte columns from the start of the line.
*/
export type LineCol {
	// One-based line number.
	line UInt
	// One-based column number within `line`.
	column UInt
}

/*
An indexed view of a source file's line starts for O(log lines) byte-offset to
`LineCol` lookup and compact single-line diagnostic rendering.
Build once with `source_map(name, text)` (single SIMD newline scan), then query any
number of byte spans without rescanning the file. Example:
`sm := source_map("main.ms", src); loc := sm.line_col(offset)`.
*/
export type SourceMap {
	// Display label for the source (typically a file path).
	name String
	// Full UTF-8 source text indexed by byte offsets in `line_starts`.
	text String
	// Zero-based byte offset of each line's first byte. Internal state.
	line_starts List[UInt]
}

// Returns the number of lines in the source (at least 1).
fn SourceMap.line_count() UInt {
	return self.line_starts.length()
}

// Converts a zero-based byte `offset` (clamped to `text.length()`) into 1-based
// `LineCol` coordinates in O(log lines) time.
fn SourceMap.line_col(offset UInt) LineCol {
	n := self.text.length()
	off := if offset < n { offset } else { n }
	row := line_index(self.line_starts, off)
	start := self.line_starts[row]
	return LineCol(line: row + 1, column: (off - start) + 1)
}

// Borrows the text of 1-based `line` without its trailing `\n` or `\r\n`, or returns
// `null` when `line` is out of range.
fn hold SourceMap.line_text(line UInt) &String? {
	if line == 0 or line > self.line_starts.length() { return null }

	row := line - 1
	start := self.line_starts[row]
	var end = if row + 1 < self.line_starts.length() {
		self.line_starts[row + 1] - 1
	} else {
		self.text.length()
	}
	bytes := self.text.view_bytes()
	if end > start and bytes[end - 1] == b'\r' {
		end -= 1
	}
	return self.text.view(start, end)
}

// Renders a compact diagnostic showing `name:line:col: message`, the source line, and
// a caret underline covering `[start, end)`.
fn SourceMap.render_span(start, end UInt, message &String) String {
	loc := self.line_col(start)
	header := f"{self.name}:{loc.line}:{loc.column}: {message}"
	src_line := self.line_text(loc.line)
	if src_line == null { return header }

	line_start := self.line_starts[loc.line - 1]
	line_end := line_start + src_line.length()
	clamped_start := if start < line_end { start } else { line_end }
	var clamped_end = if end > clamped_start { end } else { clamped_start + 1 }
	if clamped_end > line_end { clamped_end = line_end }

	width := if clamped_end > clamped_start { clamped_end - clamped_start } else { 1 }
	var gutter = ""
	bytes := src_line.view_bytes()
	prefix_len := clamped_start - line_start

	for i in 0..prefix_len {
		if i < bytes.length() and bytes[i] == b'\t' {
			gutter += "\t"
		} else {
			gutter += " "
		}
	}

	var carets = ""
	for _i in 0..width {
		carets += "^"
	}
	return f"{header}\n  {src_line}\n  {gutter}{carets}"
}

// Indexes `text` in a single pass and returns a `SourceMap` labeled with `name`.
export fn source_map(name, text String) SourceMap {
	var starts = List[UInt]()
	starts.append(0)

	bytes := text.view_bytes()
	n := bytes.length()
	var at UInt = 0

	while at < n {
		nl := bytes.index_of_byte(b'\n', at)
		if nl == null { break }

		starts.append(nl + 1)
		at = nl + 1
	}

	return SourceMap(name: name, text: text, line_starts: starts)
}

// Returns the largest index `i` such that `starts[i] <= offset`.
fn line_index(starts &List[UInt], offset UInt) UInt {
	var lo UInt = 0
	var hi = starts.length()

	while lo + 1 < hi {
		mid := lo + (hi - lo) / 2

		if starts[mid] <= offset {
			lo = mid
		} else {
			hi = mid
		}
	}

	return lo
}
