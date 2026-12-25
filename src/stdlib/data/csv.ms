import (
	Bytes, join from "@std/bytes.ms",
	ReadStream, WriteStream, through from "@std/io/io.ms",

	NO_POS, malformed_at from "@std/internal/runtime/errors.ms",
	place_of from "@std/internal/text/utf8.ms",
)

// Delimiter and line ending for parsing or writing CSV, and the row and cell bounds
// for `parse`. Invalid values return an `Error` with kind `EINVAL`.
export type CsvOptions {
	// One ASCII delimiter other than NUL, quote, CR or LF; defaults to comma.
	delimiter String = ","
	// Row terminator when writing, either LF or CRLF; defaults to LF. Parsing accepts
	// both.
	line_ending String = "\n"
	// Maximum rows `parse` returns; null adds no row budget.
	max_rows UInt?
	// Maximum cells `parse` returns across all rows; null adds no cell budget.
	max_cells UInt?
}

fn limit_error() Error {
	return Error("CSV: limit exceeded", kind: "EOVERFLOW")
}

// Parses CSV into rows of cells. Empty lines are skipped, and a quoted cell may hold
// the delimiter, quotes (written `""`) and line breaks. `options.max_rows` and
// `options.max_cells` bound large inputs and return `EOVERFLOW` when exceeded. Malformed
// input returns an `Error` with kind `EBADMSG`, the line and column in `details`.
// A CRLF inside a quoted cell reads as LF, so a cell holds one newline spelling
// whatever the file's line ending was.
export fn parse(text &String, options &CsvOptions = CsvOptions()) List[List[String]]! {
	var rows = List[List[String]]()

	each_cell(
		text,
		(r, c, cell) => {
			if r >= rows.length() { rows.append([]) } rows[r].append(cell.clone())
		},
		options,
	)?

	return ok(rows)
}

// Calls `f(row, column, cell)` for every cell of `text`, in order, without building
// rows. Rows and columns count from zero. A cell is a view of `text` that is valid only
// during the call (clone it to keep it), except that a quoted cell holding escapes is a
// fresh text. `options` and errors are as for `parse`; malformed input fails after the
// cells before it were visited.
export fn each_cell(
	text &String,
	f fn(UInt, UInt, &String) Void,
	options &CsvOptions = CsvOptions()
) Void! {
	check_options(options)?

	rows_budget := (options.max_rows or NO_POS)
	cells_budget := (options.max_cells or NO_POS)
	var reader = csv_reader(text, options.delimiter, rows_budget, cells_budget)
	var rows UInt = 0

	while true {
		if not reader.read_record(rows, f)? { break }

		rows += 1
	}
}

// Delimiter: one ASCII scalar other than quote, CR, LF or NUL. Line ending: LF or CRLF.
fn check_options(options &CsvOptions) Void! {
	d := options.delimiter.view_bytes()
	bad_delimiter := (
		d.length() != 1 or d[0] == 0 or d[0] >= 128 or d[0] == b'"' or d[0] == b'\r'
		or d[0] == b'\n'
	)
	if bad_delimiter or (options.line_ending != "\n" and options.line_ending != "\r\n") {
		return error(Error("CSV: invalid input", kind: "EINVAL"))
	}
}

// The next position of one byte value at or after a cursor, searched again only once
// passed. It is stored plus one, so 0 means nothing is cached yet.
type ByteScan {
	byte UInt8
	at UInt = 0
}

fn var ByteScan.next(data &Bytes, from UInt) UInt {
	if self.at > from { return self.at - 1 }

	found := data.index_of_byte(self.byte, from) or data.length()
	self.at = found + 1
	return found
}

// Cuts a byte stream at the line ends outside quotes and parses each complete block of
// records with `parse`.
// `pending` holds the already-scanned fragments of the unfinished record; `quoted` says whether
// that scan ended inside a quoted cell. Fragments are joined only at a record boundary
// or EOF.
type CsvRows {
	options CsvOptions
	pending List[Bytes] = []
	pending_size UInt = 0
	quoted Bool = false
	// The longest complete record the last `boundary` call passed, without its line
	// feed.
	longest UInt = 0
	max_record_bytes UInt?
}

// Offset just past the last line end outside quotes in `data`, or 0 when the block
// holds null.
fn var CsvRows.boundary(data &Bytes) UInt {
	total := data.length()
	var pos UInt = 0
	var cut UInt = 0
	var previous UInt = self.pending_size
	self.longest = 0

	var quotes = ByteScan(byte: b'"')
	var lines = ByteScan(byte: b'\n')

	while pos < total {
		quote := quotes.next(data, pos)

		if self.quoted {
			if quote >= total { break }

			self.quoted = false
			pos = quote + 1
			continue
		}

		line := lines.next(data, pos)

		if line < quote {
			self.longest = self.longest.max(previous + line - cut)
			previous = 0
			cut = line + 1
			pos = line + 1
			continue
		}

		if quote >= total { break }

		self.quoted = true
		pos = quote + 1
	}

	return cut
}

fn CsvRows.check_size(size UInt) Void! {
	limit := self.max_record_bytes
	if limit != null and size > limit { return error(limit_error()) }
}

// Holds a block with no record end until its record completes.
fn var CsvRows.hold(value Bytes) Void! {
	size := self.pending_size + value.length()
	if not value.is_empty() { self.pending.append(value) }
	self.pending_size = size
	self.check_size(self.longest)?
	return self.check_size(size)
}

// The text of the complete records in `value` up to `cut` (and the pending bytes before
// it); the rest stays pending.
fn var CsvRows.take_records(value Bytes, cut UInt) String! {
	rest := value.length() - cut
	var data = value
	var end UInt = cut

	if self.pending_size > 0 {
		self.pending.append(data)
		data = join(self.pending)
		end += self.pending_size
	}

	self.pending = []
	self.pending_size = rest
	if rest > 0 {
		self.pending.append(data.slice(end, data.length())?)
	}
	self.check_size(self.longest)?
	self.check_size(rest)?

	decoded := data.view(0, end).decode_utf8()
	if decoded == null { return error(invalid_text()) }

	return ok(decoded)
}

fn var CsvRows.step(value Bytes, var out &List[List[String]]) Void! {
	cut := self.boundary(value)
	if cut == 0 { return self.hold(value) }

	text := self.take_records(value, cut)?
	out.extend(parse(text, self.options)?)
}

fn var CsvRows.finish(var out &List[List[String]]) Void! {
	data := join(self.pending)
	self.pending = []
	self.pending_size = 0
	if data.is_empty() { return check_options(self.options) }

	self.check_size(data.length())?

	decoded := data.decode_utf8()
	if decoded == null { return error(invalid_text()) }

	out.extend(parse(decoded, self.options)?)
}

fn invalid_text() Error {
	return Error("CSV: invalid UTF-8", kind: "EBADMSG")
}

/*
Reads CSV rows from a byte stream, one `List[String]` per record, with the cells `parse` returns.

Chunks may end anywhere, including inside a quoted cell, a CRLF or a UTF-8 scalar; only the
unfinished record is buffered. `options.max_rows` and `options.max_cells` are ignored here, so
the result never depends on chunk boundaries. Use `max_record_bytes` to bound the buffered
record; exceeding it fails the read with `EOVERFLOW`. A malformed record fails the read with
`EBADMSG`, and invalid `options` with `EINVAL`. Closing the result closes `input`.
*/
export fn csv_rows(
	input ReadStream[Bytes], options &CsvOptions = CsvOptions(), max_record_bytes UInt?
) ReadStream[List[String]] {
	return through[Bytes, List[String]](
		input,
		CsvRows(
			options: CsvOptions(
				delimiter: options.delimiter.clone(),
				line_ending: options.line_ending.clone()
			),
			max_record_bytes: max_record_bytes,
		),
	)
}

// Encodes rows as CSV, with comma delimiters and LF endings by default. A cell is
// quoted only when it needs it, for example when it holds the delimiter, a quote or a
// line break. Every row, including the last, ends with the line ending. `max_bytes`
// bounds the output and returns `EOVERFLOW` when exceeded.
export fn stringify(
	rows &List[List[String]], options &CsvOptions = CsvOptions(), max_bytes UInt?
) String! {
	limit := (max_bytes or NO_POS)
	check_options(options)?

	var out = ""
	crlf := options.line_ending == "\r\n"
	delimiter := options.delimiter
	specials := f"\"\r\n{delimiter}"

	for row in rows {
		append_row(out, row, delimiter, specials, crlf)
		out += options.line_ending
		if out.length() > limit { return error(limit_error()) }
	}

	return ok(out)
}

// Appends one row without its line ending. A row of one empty cell is written as `""`
// so it is not read back as an empty line.
fn append_row(
	var out &String, row &List[String], delimiter, specials &String, crlf Bool
) Void {
	if row.length() == 1 and row[0] == "" {
		out += "\"\""
		return
	}

	var first = true

	for field in row {
		if not first { out += delimiter }
		first = false

		if needs_quotes(field, specials) {
			out += quote_field(field, crlf)
		} else {
			out += field
		}
	}
}

// `specials` is the quote, CR, LF and the one-byte delimiter.
fn needs_quotes(field, specials &String) Bool {
	if field.is_empty() { return false }
	if field.contains_any(specials) { return true }

	first := field.scalar_at(0)
	if first <= 32 or first >= 127 {
		return field.trim_start().length() != field.length()
	}

	return field == "\\."
}

fn quote_field(field &String, crlf Bool) String {
	var quoted = field.replace("\"", "\"\"")
	if crlf { quoted = quoted.replace("\r\n", "\n").replace("\n", "\r\n") }
	return f"\"{quoted}\""
}

// A sink that encodes each row as `stringify` does and puts the bytes into `output`.
type CsvRowsSink {
	output WriteStream[Bytes]
	options CsvOptions
}

fn var CsvRowsSink.write(value List[String]) Void! {
	text := stringify([value], self.options)?
	return self.output.write(text.to_bytes())
}

fn var CsvRowsSink.flush() Void! {
	return self.output.flush()
}

fn move CsvRowsSink.close() Void! {
	return self.output.close()
}

/*
Writes rows to a byte stream, each as `stringify` encodes it (quoting cells that need it, ending with the
options' line ending). Invalid `options` fail the first write with `EINVAL`. Writes delegate to `output`'s sink, which may wait.
`flush().wait()` uses that sink's completion condition; a pipe may retain up to its capacity of unread values. Closing the result closes `output`.
*/
export fn csv_writer(
	output WriteStream[Bytes], options &CsvOptions = CsvOptions()
) WriteStream[List[String]] {
	return WriteStream[List[String]](
		CsvRowsSink(output: output, options: options.clone())
	)
}

// A malformed-input error at the one-based line and character column of byte offset
// `at`.
fn invalid_at(bytes &Bytes, at UInt, reason &String) Error {
	place := place_of(bytes, at)
	return malformed_at("CSV", place.line, place.column, reason)
}

// A reader over `text` whose cells are separated by the one-byte `delimiter`.
fn csv_reader(hold text, delimiter &String, rows_budget, cells_budget UInt) Reader {
	bytes := text.to_bytes()
	total := bytes.length()
	return Reader(
		text: text, bytes: bytes, total: total,
		delimiter: delimiter.scalar_values()[0].to_uint8_wrapping(),
		rows_budget: rows_budget, cells_budget: cells_budget
	)
}

// A quoted cell and the offset just past its closing quote.
type QuotedCell {
	cell String
	end UInt
}

// Where a quoted cell ends: just past its closing quote, with the first doubled quote
// (or null) and whether there are more.
type QuoteScan {
	end UInt
	multiple Bool
	first_escape UInt?
}

// The input as bytes with a cursor. The cached offsets are the next quote, delimiter
// and LF at or after the cursor, or total when there is none; they are searched again
// only once passed. Each is stored plus one, so 0 means nothing is cached yet.
type Reader {
	text &String
	bytes Bytes
	total UInt
	delimiter UInt8
	rows_budget, cells_budget UInt
	at, quote, delimiter_at, line_at, cells UInt = 0
}

fn var Reader.reserve_cell() Void! {
	if self.cells >= self.cells_budget { return error(limit_error()) }

	self.cells += 1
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
	if byte == b'\n' { return at + 1 }
	if byte == b'\r' and at + 1 >= self.total { return at + 1 }
	if byte == b'\r' and self.bytes[at + 1] == b'\n' { return at + 2 }

	return at
}

// The cells of a line without quotes: the delimiter-separated pieces, with the one call
// of `f` the whole line shares.
fn var Reader.read_plain_record(row, line UInt, f fn(UInt, UInt, &String) Void) Void! {
	var col UInt = 0
	var last = line
	if last > self.at and self.bytes[last - 1] == b'\r' { last -= 1 }

	var start UInt = self.at

	while true {
		stop := self.next_delimiter(start)
		closes := stop >= last
		self.reserve_cell()?
		f(row, col, self.text.view(start, if closes { last } else { stop }))
		col += 1
		if closes { break }

		start = stop + 1
	}

	self.at = line
	if line < self.total { self.at = line + 1 }
}

fn var Reader.scan_quoted(start UInt) QuoteScan! {
	var at = start
	var first UInt? = null
	var multiple = false

	while true {
		close := self.next_quote(at)
		if close >= self.total {
			return error(invalid_at(self.bytes, self.at, "unterminated quoted cell"))
		}

		at = close + 1
		if not (at < self.total and self.bytes[at] == b'"') { break }

		if first == null {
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

	first := scan.first_escape
	if first == null { return inner.clone() }

	prefix := self.text.view(start, first)
	suffix := self.text.view(first + 2, scan.end - 1)
	return f"{prefix}\"{suffix}"
}

// Reads the quoted cell whose opening quote is at `open`.
fn var Reader.quoted_cell(open UInt) QuotedCell! {
	scan := self.scan_quoted(open + 1)?
	var cell = self.unescaped(open + 1, scan)
	if cell.contains("\r\n") { cell = cell.replace("\r\n", "\n") }
	return ok(QuotedCell(cell: cell, end: scan.end))
}

// Reads the quoted cell at the cursor. Returns true when it ends the record,
// or false when another cell follows.
fn var Reader.read_quoted_cell(row, col UInt, f fn(UInt, UInt, &String) Void) Bool! {
	quoted := self.quoted_cell(self.at)?
	at := quoted.end
	ended := self.line_end_after(at)

	if at >= self.total or ended > at {
		self.reserve_cell()?
		f(row, col, quoted.cell)
		self.at = ended
		return ok(true)
	}

	if self.bytes[at] != self.delimiter {
		return error(invalid_at(
			self.bytes, at, "expected a delimiter or line end after the closing quote"
		))
	}

	self.reserve_cell()?
	f(row, col, quoted.cell)
	self.at = at + 1
	return ok(false)
}

// Reads the unquoted cell at the cursor; the result is as for `read_quoted_cell`.
fn var Reader.read_bare_cell(row, col UInt, f fn(UInt, UInt, &String) Void) Bool! {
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
		if last > at and self.bytes[last - 1] == b'\r' { last -= 1 }
		self.reserve_cell()?
		f(row, col, self.text.view(at, last))
		self.at = end
		if end < self.total { self.at = end + 1 }
		return ok(true)
	}

	self.reserve_cell()?
	f(row, col, self.text.view(at, end))
	self.at = end + 1
	return ok(false)
}

fn var Reader.skip_empty_lines() Void {
	while true {
		skipped := self.line_end_after(self.at)
		if skipped == self.at { break }

		self.at = skipped
	}
}

fn var Reader.read_quoted_record(row UInt, f fn(UInt, UInt, &String) Void) Void! {
	var col UInt = 0

	while true {
		opens := self.at < self.total and self.bytes[self.at] == b'"'
		done := if opens {
			self.read_quoted_cell(row, col, f)?
		} else {
			self.read_bare_cell(row, col, f)?
		}
		if done { return ok() }

		col += 1
	}
}

// Reads the next record, skipping empty lines, and hands each cell to `f` as (row,
// column, cell): a view of the input where the cell is plain, an owned text where
// quotes were unescaped. Returns false at end of input.
fn var Reader.read_record(row UInt, f fn(UInt, UInt, &String) Void) Bool! {
	self.skip_empty_lines()
	if self.at >= self.total { return ok(false) }
	if row >= self.rows_budget { return error(limit_error()) }

	line := self.next_line(self.at)

	if self.next_quote(self.at) > line {
		self.read_plain_record(row, line, f)?
	} else {
		self.read_quoted_record(row, f)?
	}

	return ok(true)
}
