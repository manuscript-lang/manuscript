import Bytes from "@std/bytes.ms"

// A position that is absent.
NO_POS UInt := 18446744073709551615

// A malformed-input error at the one-based line and character column of byte offset
// `at`.
fn invalid_at(bytes &Bytes, at UInt, reason &String) Error {
	var line UInt = 1
	var start UInt = 0

	for i in 0..at {
		if bytes[i] == 10 {
			line += 1
			start = i + 1
		}
	}

	before := bytes.decode_utf8_range(start, at) or ""
	column := before.scalar_length() + 1
	return Error(
		f"CSV {line}:{column}: {reason}",
		kind: "EBADMSG",
		details: {
			"line": line.to_string(), "column": column.to_string(),
			"reason": reason.clone()
		},
	)
}

// A reader over `text` whose cells are separated by the one-byte `delimiter`.
export fn csv_reader(text, delimiter &String) Reader {
	bytes := text.to_bytes()
	total := bytes.length()
	return Reader(
		text: text.clone(), bytes: bytes, total: total,
		delimiter: delimiter.scalar_values()[0].to_uint8() or 0,
		delimiter_text: delimiter.clone(), at: 0, quote: 0, delimiter_at: 0, line_at: 0
	)
}

// A quoted cell and the offset just past its closing quote.
export type QuotedCell {
	cell String
	end UInt
}

// Where a quoted cell ends: just past its closing quote, with the first doubled quote
// (or NO_POS) and whether there are more.
export type QuoteScan {
	end, first_escape UInt
	multiple Bool
}

// The input as bytes with a cursor. The cached offsets are the next quote, delimiter
// and LF at or after the cursor, or total when there is none; they are searched again
// only once passed. Each is stored plus one, so 0 means nothing is cached yet.
export type Reader {
	text String
	bytes Bytes
	total UInt
	delimiter UInt8
	delimiter_text String
	at, quote, delimiter_at, line_at UInt
}

fn var Reader.next_quote(from UInt) UInt {
	if self.quote > from { return self.quote - 1 }

	found := self.bytes.index_of_byte(34, from) or self.total
	self.quote = found + 1
	return found
}

fn var Reader.next_delimiter(from UInt) UInt {
	if self.delimiter_at > from { return self.delimiter_at - 1 }

	found := self.bytes.index_of_byte(self.delimiter, from) or self.total
	self.delimiter_at = found + 1
	return found
}

fn var Reader.next_line(from UInt) UInt {
	if self.line_at > from { return self.line_at - 1 }

	found := self.bytes.index_of_byte(10, from) or self.total
	self.line_at = found + 1
	return found
}

// The offset just past the line ending at the cursor, or the cursor when the cursor
// is not at one.
fn Reader.line_end_after(at UInt) UInt {
	if at >= self.total { return at }

	byte := self.bytes[at]
	if byte == 10 { return at + 1 }
	if byte == 13 and at + 1 >= self.total { return at + 1 }
	if byte == 13 and self.bytes[at + 1] == 10 { return at + 2 }

	return at
}

// The cells of a line without quotes: the delimiter-separated pieces, with the one call
// of `f` the whole line shares.
fn var Reader.read_plain_record(row, line UInt, f fn(UInt, UInt, &String) Void) UInt {
	var col UInt = 0
	var last = line
	if last > self.at and self.bytes[last - 1] == 13 { last -= 1 }

	var start UInt = self.at

	while true {
		stop := self.next_delimiter(start)
		closes := stop >= last
		f(row, col, self.text.view(start, if closes { last } else { stop }))
		col += 1
		if closes { break }

		start = stop + 1
	}

	self.at = line
	if line < self.total { self.at = line + 1 }
	return col
}

fn var Reader.scan_quoted(start UInt) QuoteScan! {
	var at = start
	var first = NO_POS
	var multiple = false

	while true {
		close := self.next_quote(at)
		if close >= self.total {
			return error(invalid_at(self.bytes, self.at, "unterminated quoted cell"))
		}

		at = close + 1
		if not (at < self.total and self.bytes[at] == 34) { break }

		if first == NO_POS {
			first = close
		} else {
			multiple = true
		}

		at += 1
	}

	return ok(QuoteScan(end: at, first_escape: first, multiple: multiple))
}

// The cell text between `start` and the closing quote, with doubled quotes unescaped.
fn Reader.unescaped(start UInt, scan &QuoteScan) String {
	inner := self.text.view(start, scan.end - 1)
	if scan.multiple { return inner.replace("\"\"", "\"") }
	if scan.first_escape == NO_POS { return inner.clone() }

	prefix := self.text.view(start, scan.first_escape)
	suffix := self.text.view(scan.first_escape + 2, scan.end - 1)
	return f"{prefix}\"{suffix}"
}

// Reads the quoted cell whose opening quote is at `open`.
fn var Reader.quoted_cell(open UInt) QuotedCell! {
	scan := self.scan_quoted(open + 1)?
	var cell = self.unescaped(open + 1, scan)
	if cell.contains("\r\n") { cell = cell.replace("\r\n", "\n") }
	return ok(QuotedCell(cell: cell, end: scan.end))
}

// Reads the quoted cell at the cursor. Returns the cell count when it ends the record,
// or null when another cell follows.
fn var Reader.read_quoted_cell(row, col UInt, f fn(UInt, UInt, &String) Void) UInt?! {
	quoted := self.quoted_cell(self.at)?
	at := quoted.end
	ended := self.line_end_after(at)

	if at >= self.total or ended > at {
		f(row, col, quoted.cell)
		self.at = ended
		return ok(col + 1)
	}

	if self.bytes[at] != self.delimiter {
		return error(invalid_at(
			self.bytes, at, "expected a delimiter or line end after the closing quote"
		))
	}

	f(row, col, quoted.cell)
	self.at = at + 1
	return ok(null)
}

// Reads the unquoted cell at the cursor; the result is as for `read_quoted_cell`.
fn var Reader.read_bare_cell(row, col UInt, f fn(UInt, UInt, &String) Void) UInt?! {
	at := self.at
	stop := self.next_delimiter(at)
	newline := self.next_line(at)
	end := if newline < stop { newline } else { stop }
	quote := self.next_quote(at)
	if quote < end {
		return error(invalid_at(self.bytes, quote, "quote inside an unquoted cell"))
	}

	if end < stop or stop >= self.total {
		// The cell closes the record; drop the CR of a CRLF ending.
		var last = end
		if last > at and self.bytes[last - 1] == 13 { last -= 1 }
		f(row, col, self.text.view(at, last))
		self.at = end
		if end < self.total { self.at = end + 1 }
		return ok(col + 1)
	}

	f(row, col, self.text.view(at, end))
	self.at = end + 1
	return ok(null)
}

fn var Reader.skip_empty_lines() Void {
	while true {
		skipped := self.line_end_after(self.at)
		if skipped == self.at { break }

		self.at = skipped
	}
}

// Reads the next record, skipping empty lines, and hands each cell to `f` as (row,
// column, cell): a view of the input where the cell is plain, an owned text where
// quotes were unescaped. Returns the cell count, or null at end of input.
fn var Reader.read_record(row UInt, f fn(UInt, UInt, &String) Void) UInt?! {
	self.skip_empty_lines()
	if self.at >= self.total { return ok(null) }

	// A line without quotes is one record whose cells are the delimiter-separated
	// pieces.
	line := self.next_line(self.at)
	if self.next_quote(self.at) > line {
		return ok(self.read_plain_record(row, line, f))
	}

	var col UInt = 0

	while true {
		opens := self.at < self.total and self.bytes[self.at] == 34
		count := if opens {
			self.read_quoted_cell(row, col, f)?
		} else {
			self.read_bare_cell(row, col, f)?
		}
		if count != null { return ok(count) }

		col += 1
	}
}
