// ms: allow_effect std.clock.read

import (
	Bytes, join from "@std/bytes.ms",
	ReadStream, WriteStream, through from "@std/io/io.ms",

	Reader, csv_reader from "@std/internal/csv_reader.ms",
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
	max_rows Int? = null
	// Maximum cells `parse` returns across all rows; null adds no cell budget.
	max_cells Int? = null
}

// A reader over `text`, or the error of invalid options.
fn open_reader(text String, options CsvOptions) Reader! {
	valid := check_options(options)
	if valid.is_error() { return error(valid.err().clone()) }

	return ok(csv_reader(text, options.delimiter))
}

// Parses CSV into rows of cells. Empty lines are skipped, and a quoted cell may hold
// the delimiter, quotes (written `""`) and line breaks. `options.max_rows` and
// `options.max_cells` bound large inputs and return `EOVERFLOW` when exceeded. Malformed
// input returns an `Error` with kind `EBADMSG`, the line and column in `details`.
// A CRLF inside a quoted cell reads as LF, so a cell holds one newline spelling
// whatever the file's line ending was.
export fn parse(text String, options CsvOptions = CsvOptions()) List[List[String]]! {
	rows_budget := budget(options.max_rows)
	cells_budget := budget(options.max_cells)
	if rows_budget < 0 or cells_budget < 0 {
		return error(Error("CSV: invalid input", kind: "EINVAL"))
	}

	var reader = open_reader(text, options)?
	var rows = List[List[String]]()
	var cells = 0
	var row = List[String]()

	while true {
		row = []

		record := reader.read_record(
			rows.length(), (r, c, cell) => row.append(cell.clone())
		)
		if record.is_error() { return error(record.err().clone()) }

		found := record.get()
		if found == null { break }
		if rows.length() >= rows_budget or row.length() > cells_budget - cells {
			return error(Error("CSV: limit exceeded", kind: "EOVERFLOW"))
		}

		cells += row.length()
		rows.append(row.clone())
	}

	return ok(rows)
}

// Calls `f(row, column, cell)` for every cell of `text`, in order, without building
// rows. Rows and columns count from zero. A cell is a view of `text` that is valid only
// during the call (clone it to keep it), except that a quoted cell holding escapes is a
// fresh text. `options` and errors are as for `parse`; malformed input fails after the
// cells before it were visited.
export fn each_cell(
	text String,
	f fn(Int, Int, String) Void,
	options CsvOptions = CsvOptions()
) Void! {
	rows_budget := budget(options.max_rows)
	cells_budget := budget(options.max_cells)
	if rows_budget < 0 or cells_budget < 0 {
		return error(Error("CSV: invalid input", kind: "EINVAL"))
	}

	var reader = open_reader(text, options)?
	var rows = 0
	var cells = 0

	while true {
		record := reader.read_record(rows, f)
		if record.is_error() { return error(record.err().clone()) }

		found := record.get()
		if found == null { break }

		count := found
		if rows >= rows_budget or count > cells_budget - cells {
			return error(Error("CSV: limit exceeded", kind: "EOVERFLOW"))
		}

		cells += count
		rows += 1
	}
}

// The budget as a count: no budget is the largest `Int`, and a negative budget stays
// negative.
fn budget(limit Int?) Int {
	value := limit
	if value != null { return value }

	return 9223372036854775807
}

// Delimiter: one ASCII scalar other than quote, CR, LF or NUL. Line ending: LF or CRLF.
fn check_options(options CsvOptions) Void! {
	scalars := options.delimiter.scalar_values()
	if scalars.length() != 1 {
		return error(Error("CSV: invalid input", kind: "EINVAL"))
	}

	delimiter := scalars[0]
	if (
		delimiter == 0 or delimiter >= 128 or delimiter == 34 or delimiter == 13
		or delimiter == 10
	) {
		return error(Error("CSV: invalid input", kind: "EINVAL"))
	}
	if options.line_ending != "\n" and options.line_ending != "\r\n" {
		return error(Error("CSV: invalid input", kind: "EINVAL"))
	}
}

// The next position of one byte value at or after a cursor, searched again only once
// passed.
type ByteScan {
	byte UInt8
	at Int
}

fn var ByteScan.next(data Bytes, from Int) Int {
	if self.at < from { self.at = data.index_of_byte(self.byte, from) or data.length() }
	return self.at
}

// Cuts a byte stream at the line ends outside quotes and parses each complete block of
// records with `parse`.
// `pending` holds the already-scanned fragments of the unfinished record; `quoted` says whether
// that scan ended inside a quoted cell. Fragments are joined only at a record boundary
// or EOF.
type CsvRows {
	options CsvOptions
	pending List[Bytes]
	pending_size Int
	quoted Bool
	// The longest complete record the last `boundary` call passed, without its line
	// feed.
	longest Int
	max_record_bytes Int?
}

// Offset just past the last line end outside quotes in `data`, or 0 when the block
// holds null.
fn var CsvRows.boundary(data Bytes) Int {
	total := data.length()
	var pos = 0
	var cut = 0
	var previous = self.pending_size
	self.longest = 0

	var quotes = ByteScan(byte: 34, at: -1)
	var lines = ByteScan(byte: 10, at: -1)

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

fn CsvRows.check_size(size Int) Void! {
	limit := self.max_record_bytes
	if limit != null {
		if size > limit {
			return error(Error("CSV: limit exceeded", kind: "EOVERFLOW"))
		}
	}
}

// Holds a block with no record end until its record completes.
fn var CsvRows.hold(move value Bytes) Void! {
	size := self.pending_size + value.length()
	if not value.is_empty() { self.pending.append(value) }
	self.pending_size = size
	self.check_size(self.longest)?
	return self.check_size(size)
}

// The text of the complete records in `value` up to `cut` (and the pending bytes before
// it); the rest stays pending.
fn var CsvRows.take_records(move value Bytes, cut Int) String! {
	rest := value.length() - cut
	var data = value
	var end = cut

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

	decoded := data.decode_utf8_range(0, end)
	if decoded == null { return error(invalid_text()) }

	return ok(decoded)
}

fn var CsvRows.step(move value Bytes, var out List[List[String]]) Void! {
	cut := self.boundary(value)
	if cut == 0 { return self.hold(value) }

	text := self.take_records(value, cut)?
	return write_rows(parse(text, self.options)?, out)
}

fn var CsvRows.finish(var out List[List[String]]) Void! {
	data := join(self.pending)
	self.pending = []
	self.pending_size = 0
	if data.is_empty() { return check_options(self.options) }

	self.check_size(data.length())?

	decoded := data.decode_utf8()
	if decoded == null { return error(invalid_text()) }

	text := decoded
	return write_rows(parse(text, self.options)?, out)
}

fn invalid_text() Error {
	return Error("CSV: invalid UTF-8", kind: "EBADMSG")
}

fn write_rows(rows List[List[String]], var out List[List[String]]) Void! {
	out.extend(rows)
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
	move input ReadStream[Bytes], options CsvOptions = CsvOptions(),
	max_record_bytes Int? = null
) ReadStream[List[String]] {
	return through[Bytes, List[String]](
		input,
		CsvRows(
			options: CsvOptions(
				delimiter: options.delimiter.clone(),
				line_ending: options.line_ending.clone()
			),
			max_record_bytes: max_record_bytes,
			pending: [],
			pending_size: 0,
			quoted: false,
			longest: 0,
		),
	)
}

// Encodes rows as CSV, with comma delimiters and LF endings by default. A cell is
// quoted only when it needs it, for example when it holds the delimiter, a quote or a
// line break. Every row, including the last, ends with the line ending. `max_bytes`
// bounds the output and returns `EOVERFLOW` when exceeded.
export fn stringify(
	rows List[List[String]], options CsvOptions = CsvOptions(), max_bytes Int? = null
) String! {
	limit := budget(max_bytes)
	if limit < 0 { return error(Error("CSV: invalid input", kind: "EINVAL")) }

	valid := check_options(options)
	if valid.is_error() { return error(valid.err().clone()) }

	var out = ""
	crlf := options.line_ending == "\r\n"
	delimiter := options.delimiter.clone()
	specials := f"\"\r\n{delimiter}"

	for row in rows {
		append_row(out, row, delimiter, specials, crlf)
		out += options.line_ending
		if out.length() > limit {
			return error(Error("CSV: limit exceeded", kind: "EOVERFLOW"))
		}
	}

	return ok(out)
}

// Appends one row without its line ending. A row of one empty cell is written as `""`
// so it is not read back as an empty line.
fn append_row(
	var out String, row List[String], delimiter, specials String, crlf Bool
) Void {
	if row.length() == 1 and row[0] == "" {
		out += "\"\""
		return
	}

	var first = true

	for field in row {
		if not first { out += delimiter }
		first = false
		out += if needs_quotes(field, specials) {
			quote_field(field, crlf)
		} else {
			field.clone()
		}
	}
}

// `specials` is the quote, CR, LF and the one-byte delimiter.
fn needs_quotes(field, specials String) Bool {
	if field.is_empty() { return false }
	if field.contains_any(specials) { return true }

	first := field.scalar_at(0)
	if first <= 32 or first >= 127 { return field.chars()[0].trim() == "" }

	return field == "\\."
}

fn replaced(text, old, new String) String {
	return text.replace(old, new)
}

fn quote_field(field String, crlf Bool) String {
	var quoted = replaced(field, "\"", "\"\"")
	if crlf { quoted = replaced(replaced(quoted, "\r\n", "\n"), "\n", "\r\n") }
	return f"\"{quoted}\""
}

// A sink that encodes each row as `stringify` does and puts the bytes into `output`.
type CsvRowsSink {
	output WriteStream[Bytes]
	options CsvOptions
}

fn var CsvRowsSink.write(move value List[String]) Void! {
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
	move output WriteStream[Bytes], options CsvOptions = CsvOptions()
) WriteStream[List[String]] {
	return WriteStream[List[String]](
		CsvRowsSink(output: output, options: options.clone())
	)
}
