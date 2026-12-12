// The TOML subset of `ms.toml`, read with the position of every table header, key and
// value so a manifest error can name its line and column. Like
// src/compiler/project/toml.c it reads `[table]` headers and `key = value` lines whose
// values are strings, arrays (also across lines) or one-line inline tables. Any other
// value keeps its raw text so the manifest can name its key in the error.
// `name.field = v` and `[dependencies.name]` fold into an inline-table entry; other
// dotted keys, multi-line strings and array tables are not read.
import (
	Bytes, BytesBuilder from "@std/bytes.ms",
	expect_equal, expect_true from "@std/test/test.ms",
)

// A place in the manifest: the byte offset from the start of the file, and the line and
// column, which count from one in bytes.
export type Pos {
	offset, line, column Int
}

export type TomlTable {
	name String
	// The `[` of the header.
	at Pos
}

export enum TomlKind {
	Other
	String
	Array
	Table
}

// One element of an array (no key) or one field of an inline table.
export type TomlField {
	// The string decoded, or the raw text of any other value.
	text String
	is_string Bool
	at Pos
	// The name of an inline-table field; empty for an array element.
	key String = ""
}

export type TomlEntry {
	// The index in `TomlDocument.tables`, or -1 before the first header.
	table Int
	key String
	key_at, value_at Pos
	// The string value decoded, or the raw text of any other value.
	text String = ""
	is_string Bool = false
	kind TomlKind = TomlKind.Other
	// The elements of an array or the fields of an inline table.
	fields List[TomlField] = []
}

export type TomlDocument {
	tables List[TomlTable] = []
	entries List[TomlEntry] = []
}

// The error for `why` at `at`. The message starts with the line and column. The
// details hold them, the byte offset and `why` alone, for a reader that places the
// error itself.
export fn error_at(at &Pos, why &String) Error {
	return Error(
		f"{at.line}:{at.column}: {why}",
		details: {
			"line": at.line.to_string(), "column": at.column.to_string(),
			"offset": at.offset.to_string(), "reason": why.clone()
		},
	)
}

// The position the first line holds, for a manifest that has no better place.
export fn start_of_file() Pos => Pos(0, 1, 1)

// Byte values the reader tests.
TAB := 9
NEWLINE := 10
RETURN := 13
SPACE := 32
DOUBLE_QUOTE := 34
HASH := 35
SINGLE_QUOTE := 39
COMMA := 44
DOT := 46
EQUALS := 61
LEFT_BRACKET := 91
BACKSLASH := 92
RIGHT_BRACKET := 93
LEFT_BRACE := 123
RIGHT_BRACE := 125
// The text after a table header that opens a dependency: `[dependencies.name]`.
DEPENDENCY_HEADER := "dependencies."

// A string or key read from the text, and the offset after it.
type Piece {
	after Int
	text String
}

// What the reader of one document knows. Positions are found by moving a cursor
// forward through the lines, so reading stays linear in the size of the manifest.
type Scanner {
	data Bytes
	// The bytes of a byte-order mark that came before `data`.
	bom Int
	// The offset of the line being read, and where the next line starts.
	at, resume Int
	// The place the position cursor stands at and the line it is in.
	cursor, cursor_line, cursor_line_start Int
	// The entry a `[dependencies.name]` header opened, or -1.
	open Int
	document TomlDocument
}

fn byte_at(scanner &Scanner, at Int) Int {
	if at < 0 or at >= scanner.data.length().to_int_wrapping() { return -1 }
	return scanner.data.get(at.to_uint64_wrapping()).to_int()
}

fn is_blank(b Int) Bool => b == SPACE or b == TAB

fn is_bare(b Int) Bool {
	return (
		(b >= 97 and b <= 122) or (b >= 65 and b <= 90) or (b >= 48 and b <= 57)
		or b == 95 or b == 45
	)
}

fn text_between(scanner &Scanner, start, end Int) String {
	return (
		scanner.data.view(
			start.to_uint64_wrapping(), end.to_uint64_wrapping()
		).decode_utf8()
		or ""
	)
}

// The position of the byte at `offset`.
fn position_at(var scanner &Scanner, offset Int) Pos {
	if scanner.cursor_line == 0 or offset < scanner.cursor {
		scanner.cursor = 0
		scanner.cursor_line = 1
		scanner.cursor_line_start = 0
	}

	limit := if offset < scanner.data.length().to_int_wrapping() { offset } else { scanner.data.length().to_int_wrapping() }

	for i in scanner.cursor..limit {
		if scanner.data.get(i.to_uint64_wrapping()).to_int() == NEWLINE {
			scanner.cursor_line += 1
			scanner.cursor_line_start = i + 1
		}
	}

	scanner.cursor = limit
	return Pos(
		offset + scanner.bom, scanner.cursor_line,
		offset - scanner.cursor_line_start + 1
	)
}

fn fail(var scanner &Scanner, offset Int, why &String) Error {
	return error_at(position_at(scanner, offset), f"invalid ms.toml: {why}")
}

// The offset of the newline that ends the line holding `at`, or the end of the text.
fn line_end_of(scanner &Scanner, at Int) Int {
	var end = at
	while (
		end < scanner.data.length().to_int_wrapping()
		and byte_at(scanner, end) != NEWLINE
	) {
		end += 1
	}
	return end
}

fn skip_blank(scanner &Scanner, at, end Int) Int {
	var i = at
	while i < end and is_blank(byte_at(scanner, i)) {
		i += 1
	}
	return i
}

// Skips blanks and, in an array, line breaks and comments.
fn skip_space(scanner &Scanner, at Int, lines Bool) Int {
	var i = at

	while i < scanner.data.length().to_int_wrapping() {
		b := byte_at(scanner, i)

		if is_blank(b) or (lines and (b == NEWLINE or b == RETURN)) {
			i += 1
		} else if lines and b == HASH {
			i = line_end_of(scanner, i)
		} else {
			break
		}
	}

	return i
}

fn only_comment(scanner &Scanner, at, end Int) Bool {
	i := skip_blank(scanner, at, end)
	return i == end or byte_at(scanner, i) == HASH
}

// The end of the content of a line: before a `#` comment that is not inside a string,
// without trailing blanks.
fn content_end(scanner &Scanner, from, end Int) Int {
	var quote = 0
	var i = from

	while i < end {
		b := byte_at(scanner, i)

		if quote != 0 {
			if quote == DOUBLE_QUOTE and b == BACKSLASH { i += 1 }
			if b == quote { quote = 0 }
		} else if b == DOUBLE_QUOTE or b == SINGLE_QUOTE {
			quote = b
		} else if b == HASH {
			break
		}

		i += 1
	}

	if i > end { i = end }
	while i > from and is_blank(byte_at(scanner, i - 1)) {
		i -= 1
	}
	return i
}

// The byte an escape writes, or -1 for an escape the manifest does not read.
fn escaped(b Int) Int {
	if b == 98 { return 8 }
	if b == 116 { return TAB }
	if b == 110 { return NEWLINE }
	if b == 102 { return 12 }
	if b == 114 { return RETURN }
	if b == DOUBLE_QUOTE or b == BACKSLASH { return b }

	return -1
}

// Reads the quoted string that starts at `at`, which stays on the line ending at `end`.
fn read_string(var scanner &Scanner, at, end Int) Piece! {
	quote := byte_at(scanner, at)
	var out = BytesBuilder()
	var i = at + 1

	while i < end and byte_at(scanner, i) != quote {
		b := byte_at(scanner, i)

		if quote == DOUBLE_QUOTE and b == BACKSLASH {
			written := escaped(byte_at(scanner, i + 1))
			if written < 0 {
				return error(fail(scanner, at, "unsupported escape in a string"))
			}

			out.append(written.to_uint8() or 0)
			i += 2
			continue
		}

		out.append(scanner.data.get(i.to_uint64_wrapping()))
		i += 1
	}

	if i >= end { return error(fail(scanner, at, "unterminated string")) }

	return ok(Piece(i + 1, out.drain().decode_utf8() or ""))
}

fn read_key(var scanner &Scanner, at, end Int) Piece! {
	first := byte_at(scanner, at)
	if first == DOUBLE_QUOTE or first == SINGLE_QUOTE {
		return read_string(scanner, at, end)
	}

	var i = at
	while i < end and is_bare(byte_at(scanner, i)) {
		i += 1
	}
	if i == at { return error(fail(scanner, at, "expected a key")) }

	return ok(Piece(i, text_between(scanner, at, i)))
}

// The index of the entry `key` of `table` that holds a table's fields, made when
// missing; -1 when `key` is taken by another kind of value.
fn table_entry(var scanner &Scanner, table Int, key &String, key_at &Pos) Int {
	for i in 0..scanner.document.entries.length().to_int_wrapping() {
		entry := scanner.document.entries[i]
		if entry.table == table and entry.key == key {
			return if entry.kind == TomlKind.Table { i } else { -1 }
		}
	}

	scanner.document.entries.append(TomlEntry(
		table: table, key: key.clone(), kind: TomlKind.Table, key_at: key_at.clone(),
		value_at: key_at.clone()
	))
	return (scanner.document.entries.length() - 1).to_int_wrapping()
}

// `[dependencies.name]`: the fields below it belong to the dependency `name` of the
// `[dependencies]` table.
fn read_dependency_header(var scanner &Scanner, at, close Int) Void! {
	piece := read_key(
		scanner, at + 1 + DEPENDENCY_HEADER.length().to_int_wrapping(), close
	)?
	if piece.after != close {
		return error(fail(scanner, at, "unsupported table header"))
	}

	var table = -1
	for t in 0..scanner.document.tables.length().to_int_wrapping() {
		if scanner.document.tables[t].name == "dependencies" { table = t }
	}

	here := position_at(scanner, at)

	if table < 0 {
		scanner.document.tables.append(TomlTable("dependencies", here.clone()))
		table = (scanner.document.tables.length() - 1).to_int_wrapping()
	}

	for entry in scanner.document.entries {
		if entry.table == table and entry.key == piece.text {
			return error(fail(scanner, at, "duplicate key"))
		}
	}
	scanner.open = table_entry(scanner, table, piece.text, here)
}

fn read_header(var scanner &Scanner, at, end Int) Void! {
	var close = at + 1
	while close < end and byte_at(scanner, close) != RIGHT_BRACKET {
		close += 1
	}
	if close >= end or byte_at(scanner, at + 1) == LEFT_BRACKET {
		return error(fail(scanner, at, "unsupported table header"))
	}
	if not only_comment(scanner, close + 1, end) {
		return error(
			fail(
				scanner, close + 1, "unexpected content after a table header"
			)
		)
	}

	name := text_between(scanner, at + 1, close)
	scanner.open = -1
	if name.starts_with(DEPENDENCY_HEADER) {
		return read_dependency_header(scanner, at, close)
	}
	if scanner.document.tables.any(table => table.name == name) {
		return error(fail(scanner, at, "duplicate key"))
	}

	header := TomlTable(name, position_at(scanner, at))
	scanner.document.tables.append(header)
}

// A value read inside an array, inline table or dotted key, and the offset after it.
type Element {
	field TomlField
	after Int
}

// A string, or the raw text of a value, ending at a `,` or `closer` outside strings and
// nested brackets.
fn read_element(var scanner &Scanner, at, closer Int) Element! {
	here := position_at(scanner, at)
	first := byte_at(scanner, at)

	if first == DOUBLE_QUOTE or first == SINGLE_QUOTE {
		piece := read_string(scanner, at, line_end_of(scanner, at))?
		return ok(Element(
			TomlField(text: piece.text.clone(), is_string: true, at: here), piece.after
		))
	}

	var i = at
	var depth = 0

	while i < scanner.data.length().to_int_wrapping() and byte_at(scanner, i) != NEWLINE {
		b := byte_at(scanner, i)
		if depth == 0 and (b == COMMA or b == closer or b == HASH) { break }

		if b == DOUBLE_QUOTE or b == SINGLE_QUOTE {
			i = read_string(scanner, i, line_end_of(scanner, i))?.after
			continue
		}

		if b == LEFT_BRACKET or b == LEFT_BRACE { depth += 1 }
		if b == RIGHT_BRACKET or b == RIGHT_BRACE { depth -= 1 }
		i += 1
	}

	var stop = i
	while (
		stop > at
		and (
			is_blank(byte_at(scanner, stop - 1)) or byte_at(scanner, stop - 1) == RETURN
		)
	) {
		stop -= 1
	}
	return ok(Element(
		TomlField(text: text_between(scanner, at, stop), is_string: false, at: here), i
	))
}

// Reads the array that starts at `at` into `entry`; returns the offset after it.
fn read_array(var scanner &Scanner, at Int, var entry &TomlEntry) Int! {
	entry.kind = TomlKind.Array

	var i = skip_space(scanner, at + 1, true)

	while (
		i < scanner.data.length().to_int_wrapping()
		and byte_at(scanner, i) != RIGHT_BRACKET
	) {
		element := read_element(scanner, i, RIGHT_BRACKET)?
		entry.fields.append(element.field.clone())
		i = element.after
		i = skip_space(scanner, i, true)

		if i < scanner.data.length().to_int_wrapping() and byte_at(scanner, i) == COMMA {
			i = skip_space(scanner, i + 1, true)
		} else if (
			i >= scanner.data.length().to_int_wrapping()
			or byte_at(scanner, i) != RIGHT_BRACKET
		) {
			return error(fail(scanner, i, "expected `,` or `]` in an array"))
		}
	}

	if i >= scanner.data.length().to_int_wrapping() {
		return error(fail(scanner, at, "unterminated array"))
	}

	entry.text = text_between(scanner, at, i + 1)
	return ok(i + 1)
}

// Reads the inline table that starts at `at` into `entry`; returns the offset after it.
fn read_inline_table(var scanner &Scanner, at Int, var entry &TomlEntry) Int! {
	entry.kind = TomlKind.Table

	end := line_end_of(scanner, at)
	var i = skip_space(scanner, at + 1, false)

	while i < end and byte_at(scanner, i) != RIGHT_BRACE {
		key_start := i
		key := read_key(scanner, i, end)?
		i = skip_space(scanner, key.after, false)
		if i >= end or byte_at(scanner, i) != EQUALS {
			return error(fail(scanner, i, "expected `=` after a key"))
		}

		i = skip_space(scanner, i + 1, false)
		if i >= end { return error(fail(scanner, i, "expected a value")) }

		element := read_element(scanner, i, RIGHT_BRACE)?
		i = element.after
		if entry.fields.any(field => field.key == key.text) {
			return error(fail(scanner, key_start, "duplicate key"))
		}

		entry.fields.append(TomlField(
			key: key.text.clone(), text: element.field.text.clone(),
			is_string: element.field.is_string, at: position_at(scanner, key_start)
		))
		i = skip_space(scanner, i, false)

		if i < end and byte_at(scanner, i) == COMMA {
			i = skip_space(scanner, i + 1, false)
		} else if i >= end or byte_at(scanner, i) != RIGHT_BRACE {
			return error(fail(scanner, i, "expected `,` or `}` in an inline table"))
		}
	}

	if i >= end { return error(fail(scanner, at, "unterminated inline table")) }

	entry.text = text_between(scanner, at, i + 1)
	return ok(i + 1)
}

// Reads the value at `at` of the line ending at `end` into `entry`. A value that spans
// lines moves where the next line starts.
fn read_value(var scanner &Scanner, at, end Int, var entry &TomlEntry) Void! {
	entry.value_at = position_at(scanner, at)
	if at >= end { return error(fail(scanner, at, "expected a value")) }

	first := byte_at(scanner, at)
	var after = end

	if first == DOUBLE_QUOTE or first == SINGLE_QUOTE {
		if (
			at + 2 < end and byte_at(scanner, at + 1) == first
			and byte_at(scanner, at + 2) == first
		) {
			return error(fail(scanner, at, "multi-line strings are not supported"))
		}

		piece := read_string(scanner, at, end)?
		entry.text = piece.text.clone()
		entry.kind = TomlKind.String
		entry.is_string = true
		after = piece.after
	} else if first == LEFT_BRACKET {
		after = read_array(scanner, at, entry)?
	} else if first == LEFT_BRACE {
		after = read_inline_table(scanner, at, entry)?
	} else {
		entry.text = text_between(scanner, at, content_end(scanner, at, end))
		return ok(void)
	}

	last := line_end_of(scanner, after)
	content := if last > after and byte_at(scanner, last - 1) == RETURN {
		last - 1
	} else {
		last
	}
	if not only_comment(scanner, after, content) {
		return error(fail(scanner, after, "unexpected content after a value"))
	}

	scanner.resume = last + 1
}

// `key = value` of a dotted key or a `[dependencies.name]` table, added to the table
// entry `index`.
fn read_field(var scanner &Scanner, index, at, end Int) Void! {
	key_start := at
	key := read_key(scanner, at, end)?
	i := skip_blank(scanner, key.after, end)
	if i >= end or byte_at(scanner, i) != EQUALS {
		return error(fail(scanner, i, "expected `=` after a key"))
	}

	value_start := skip_blank(scanner, i + 1, end)
	if value_start >= end {
		return error(fail(scanner, value_start, "expected a value"))
	}

	element := read_element(scanner, value_start, 0)?
	if not only_comment(scanner, element.after, end) {
		return error(fail(scanner, element.after, "unexpected content after a value"))
	}
	if scanner.document.entries[index].fields.any(field => field.key == key.text) {
		return error(fail(scanner, key_start, "duplicate key"))
	}

	field := TomlField(
		key: key.text.clone(), text: element.field.text.clone(),
		is_string: element.field.is_string, at: position_at(scanner, key_start)
	)
	scanner.document.entries[index].fields.append(field)
}

fn read_assignment(var scanner &Scanner, at, end Int) Void! {
	table := scanner.document.tables.length().to_int_wrapping() - 1
	key_at := position_at(scanner, at)
	if scanner.open >= 0 { return read_field(scanner, scanner.open, at, end) }

	key := read_key(scanner, at, end)?

	if key.after < end and byte_at(scanner, key.after) == DOT {
		index := table_entry(scanner, table, key.text, key_at)
		if index < 0 { return error(fail(scanner, key.after, "duplicate key")) }

		return read_field(scanner, index, key.after + 1, end)
	}

	i := skip_blank(scanner, key.after, end)
	if i >= end or byte_at(scanner, i) != EQUALS {
		return error(fail(scanner, i, "expected `=` after a key"))
	}

	var entry = TomlEntry(
		table: table, key: key.text.clone(), key_at: key_at.clone(),
		value_at: key_at.clone()
	)
	read_value(scanner, skip_blank(scanner, i + 1, end), end, entry)?
	if scanner.document.entries.any(
		seen => (seen.table == table and seen.key == entry.key)
	) {
		return error(fail(scanner, at, "duplicate key"))
	}

	scanner.document.entries.append(entry)
}

fn read_line(var scanner &Scanner, end Int) Void! {
	var stop = end
	if stop > scanner.at and byte_at(scanner, stop - 1) == RETURN { stop -= 1 }

	at := skip_blank(scanner, scanner.at, stop)
	if at == stop or byte_at(scanner, at) == HASH { return ok(void) }
	if byte_at(scanner, at) == LEFT_BRACKET { return read_header(scanner, at, stop) }

	return read_assignment(scanner, at, stop)
}

// Reads `text`, the contents of an `ms.toml`. A syntax error names its line and column.
export fn parse_manifest(text &String) TomlDocument! {
	bom := if text.starts_with("\u{FEFF}") { 3 } else { 0 }
	raw := text.view_bytes()
	data := raw.slice(bom.to_uint64_wrapping(), raw.length())?
	var scanner = Scanner(
		data: data.clone(), bom: bom, at: 0, resume: 0, cursor: 0, cursor_line: 0,
		cursor_line_start: 0, open: -1, document: TomlDocument()
	)

	while scanner.at <= data.length().to_int_wrapping() {
		end := line_end_of(scanner, scanner.at)
		scanner.resume = end + 1
		read_line(scanner, end)?
		scanner.at = scanner.resume
	}

	return ok(scanner.document.clone())
}

test "tables, keys and values carry their line and column" {
	document := parse_manifest(
		"# a manifest\n[project]\nname = \"app\"\n  source = 'src' # here\n"
	)?
	expect_equal(document.tables.length(), 1)?
	expect_equal(document.tables[0].name, "project")?
	expect_equal(document.tables[0].at.line, 2)?
	expect_equal(document.tables[0].at.column, 1)?
	expect_equal(document.tables[0].at.offset, 13)?
	expect_equal(document.entries.length(), 2)?

	name := document.entries[0].clone()
	expect_equal(name.key, "name")?
	expect_equal(name.text, "app")?
	expect_true(name.is_string)?
	expect_equal(name.key_at.line, 3)?
	expect_equal(name.key_at.column, 1)?
	expect_equal(name.value_at.line, 3)?
	expect_equal(name.value_at.column, 8)?

	source := document.entries[1].clone()
	expect_equal(source.text, "src")?
	expect_equal(source.key_at.line, 4)?
	expect_equal(source.key_at.column, 3)?
	expect_equal(source.value_at.column, 12)?
}

test "arrays across lines keep each element's position" {
	document := parse_manifest(
		"[project]\neffects = [\n\t\"std.net.*\", # net\n\t\"std.fs.read\",\n]\nname = \"a\"\n"
	)?
	effects := document.entries[0].clone()
	expect_true(effects.kind == TomlKind.Array)?
	expect_equal(effects.fields.length(), 2)?
	expect_equal(effects.fields[0].text, "std.net.*")?
	expect_equal(effects.fields[0].at.line, 3)?
	expect_equal(effects.fields[0].at.column, 2)?
	expect_equal(effects.fields[1].at.line, 4)?
	expect_equal(document.entries[1].key_at.line, 6)?
}

test "inline tables and dependency headers fold into table entries" {
	document := parse_manifest(
		"[dependencies]\n\"@pg\" = { url = \"u\", tag = \"v1\" }\n[dependencies.wire]\nurl = \"w\"\n"
	)?
	expect_equal(document.tables.length(), 1)?
	expect_equal(document.entries.length(), 2)?

	pg := document.entries[0].clone()
	expect_equal(pg.key, "@pg")?
	expect_true(pg.kind == TomlKind.Table)?
	expect_equal(pg.fields.length(), 2)?
	expect_equal(pg.fields[1].key, "tag")?
	expect_equal(pg.fields[1].at.line, 2)?
	expect_equal(pg.fields[1].at.column, 22)?

	wire := document.entries[1].clone()
	expect_equal(wire.key, "wire")?
	expect_equal(wire.fields[0].key, "url")?
	expect_equal(wire.fields[0].at.line, 4)?
}

test "a byte-order mark shifts the offset but not the column" {
	document := parse_manifest("\u{FEFF}[project]\nname = \"a\"\n")?
	expect_equal(document.tables[0].at.offset, 3)?
	expect_equal(document.tables[0].at.line, 1)?
	expect_equal(document.tables[0].at.column, 1)?
}

test "a syntax error names its line and column" {
	failure := parse_manifest("[project]\nname = \"app\"\nsource = \"src\n")
	expect_true(failure.is_error())?
	expect_equal(failure.err().message, "3:10: invalid ms.toml: unterminated string")?
	expect_equal(failure.err().details.get("line"), "3")?
	expect_equal(failure.err().details.get("column"), "10")?
}

test "a duplicate key and a stray token are placed" {
	duplicate := parse_manifest("[project]\nname = \"a\"\nname = \"b\"\n")
	expect_equal(duplicate.err().message, "3:1: invalid ms.toml: duplicate key")?

	trailing := parse_manifest("[project\nname = \"a\"\n")
	expect_equal(
		trailing.err().message, "1:1: invalid ms.toml: unsupported table header"
	)?

	extra := parse_manifest("[project] name\n")
	expect_equal(
		extra.err().message,
		"1:10: invalid ms.toml: unexpected content after a table header"
	)?
}
