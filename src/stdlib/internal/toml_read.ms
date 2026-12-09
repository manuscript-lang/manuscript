// The TOML document reader (`@std/data/toml.ms`): builds the table tree, validating key
// and table rules, with scalars left as `Scalar` values.
import (
	Bytes from "@std/bytes.ms",

	COMMA,
	DOUBLE_QUOTE,
	EQUALS,
	HASH,
	LEFT_BRACE,
	LEFT_BRACKET,
	Lexer,
	NEWLINE,
	RIGHT_BRACE,
	RIGHT_BRACKET,
	SINGLE_QUOTE,
	SPACE,
	TAB,
	advance,
	bare_key_byte,
	byte_at,
	cursor,
	invalid,
	key_path,
	locate,
	peek,
	slice_text,
	space,
	string_value,
	token_end,
	toml_invalid from "@std/internal/toml_lex.ms",
	Scalar, classify, date_valid from "@std/internal/toml_scalar.ms",
)

// Tables are stored in the reader and referenced by index, so a parent can name a child
// that later keys keep extending without two copies of the same table.
export enum Node {
	Leaf(value Scalar)
	TableNode(id UInt)
	ArrayNode(values List[Node])
	TableArray(slot UInt)
}

// The parsed tree: the entries of table `id` are `entries[id]`, and the tables of a
// table array are `arrays[slot]`.
export type Document {
	entries List[Map[String, Node]]
	arrays List[List[UInt]]
	root UInt
}

// Table flags. A table's entries live at the same index of `Reader.entries`.
type Table {
	explicit, dotted, sealed Bool
}

type Reader {
	lex Lexer
	// The nesting depth of the table that bare `key = value` lines go into.
	depth, values UInt
	tables List[Table]
	doc Document
	max_depth, max_values UInt?
}

fn new_table(var reader Reader, explicit, dotted Bool) UInt {
	reader.tables.append(Table(explicit: explicit, dotted: dotted, sealed: false))
	reader.doc.entries.append(Map[String, Node]())
	return reader.tables.length() - 1
}

fn flags(hold reader Reader, id UInt) &Table {
	return reader.tables[id]
}

fn store_flags(var reader Reader, id UInt, move flags Table) Void {
	reader.tables.set(id, flags)
}

fn lookup(hold reader Reader, id UInt, hold key String) &Node? {
	return reader.doc.entries[id].get(key)
}

// Adds an entry to the table's map in place.
fn put(var reader Reader, id UInt, move key String, move node Node) Void {
	reader.doc.entries[id].add(key, node)
}

fn put_array(var reader Reader, id UInt, key String, first UInt) Void {
	reader.doc.arrays.append([first])
	put(reader, id, key.clone(), Node.TableArray(reader.doc.arrays.length() - 1))
}

fn reject(reader Reader, reason String) Error {
	return invalid(reader.lex, reason)
}

fn within(value UInt, limit UInt?) Bool {
	maximum := limit
	if maximum != null { return value <= maximum }

	return true
}

fn limit_exceeded() Error {
	return Error("TOML limit exceeded", kind: "EOVERFLOW")
}

fn allocate(var reader Reader) Void! {
	reader.values += 1
	if not within(reader.values, reader.max_values) { return error(limit_exceeded()) }
}

fn budget(reader Reader, depth UInt) Void! {
	if not within(depth, reader.max_depth) { return error(limit_exceeded()) }
}

// A dotted-key step into an existing table, honoring the rules for closed and
// explicitly defined tables.
fn open_table(var reader Reader, id UInt, dotted Bool) Result[UInt, Error] {
	var state = flags(reader, id).clone()
	if state.sealed { return error(reject(reader, "inline table is closed")) }
	if dotted and state.explicit {
		return error(reject(reader, "dotted key extends an explicit table"))
	}

	if dotted and not state.dotted {
		state.dotted = true
		store_flags(reader, id, state)
	}

	return ok(id)
}

// A step into the last table of a table array.
fn last_table(reader Reader, slot UInt, dotted Bool) Result[UInt, Error] {
	if dotted {
		return error(reject(reader, "dotted key extends a table array"))
	}

	last := reader.doc.arrays[slot].last()
	if last != null { return ok(last) }

	return error(reject(reader, "table array is empty"))
}

fn existing_child(var reader Reader, node Node, dotted Bool) Result[UInt, Error] {
	match node {
		TableNode(id) => return open_table(reader, id, dotted)
		TableArray(slot) => return last_table(reader, slot, dotted)
		_ => return error(reject(reader, "key is already a value"))
	}
}

fn child(var reader Reader, parent UInt, key String, dotted Bool) Result[UInt, Error] {
	if flags(reader, parent).sealed {
		return error(reject(reader, "inline table is closed"))
	}

	existing := lookup(reader, parent, key).clone()
	if existing != null { return existing_child(reader, existing, dotted) }

	allocate(reader)?

	created := new_table(reader, explicit: false, dotted)
	put(reader, parent, key.clone(), Node.TableNode(created))
	return ok(created)
}

fn append_table(
	var reader Reader, parent UInt, key String, next UInt
) Result[Void, Error] {
	existing := lookup(reader, parent, key).clone()
	node := existing

	if node != null {
		match node {
			TableArray(slot) => {
				reader.doc.arrays[slot].append(next)
				return ok()
			}
			_ => return error(reject(reader, "table array conflicts with value"))
		}
	}

	allocate(reader)?
	put_array(reader, parent, key, next)
}

fn assign(var reader Reader, parent UInt, keys List[String], move value Node) Result[
	Void, Error
] {
	var current = parent
	var index UInt = 0

	while index + 1 < keys.length() {
		current = child(
			reader: reader, parent: current, key: (keys[index].clone()), dotted: true
		)?
		index += 1
	}

	return assign_one(
		reader: reader, parent: current, key: keys.last().clone() or "", value: value
	)
}

// Adds a key that must not exist yet to an open table.
fn assign_one(var reader Reader, parent UInt, key String, move value Node) Result[
	Void, Error
] {
	if flags(reader, parent).sealed {
		return error(reject(reader, "duplicate or closed key"))
	}

	before := reader.doc.entries[parent].length()
	reader.doc.entries[parent].add_default(key.clone(), value)
	if reader.doc.entries[parent].length() == before {
		return error(reject(reader, "duplicate or closed key"))
	}
}

// Reads `key =` when the key is one plain bare word; otherwise leaves the cursor where
// it was.
fn simple_key(var reader Reader) String? {
	space(reader.lex, multiline: false)

	start := cursor(reader.lex)
	var end = start
	while bare_key_byte(byte_at(reader.lex.data, end)) { end += 1 }
	if end == start { return null }

	var after = end
	var b = byte_at(reader.lex.data, after)

	while b == SPACE or b == TAB {
		after += 1
		b = byte_at(reader.lex.data, after)
	}

	if b != EQUALS { return null }

	reader.lex.pos = after + 1
	return slice_text(reader.lex, start, end)
}

// Reads `keys = value` into the table, where `depth` is the nesting depth of the table.
fn key_value(var reader Reader, table, depth UInt) Void! {
	key := simple_key(reader)

	if key != null {
		value := read_value(reader, depth + 1)?
		return assign_one(reader: reader, parent: table, key: key, value: value)
	}

	keys := key_path(reader.lex)?
	if advance(reader.lex) != EQUALS {
		return error(reject(reader, "expected equals"))
	}

	value := read_value(reader, depth + keys.length())?
	return assign(reader: reader, parent: table, keys: keys, value: value)
}

fn seal(var reader Reader, value Node) Void {
	match value {
		TableNode(id) => {
			var state = flags(reader, id).clone()
			if state.sealed { return }

			state.sealed = true
			store_flags(reader, id, state)
			for entry in reader.doc.entries[id].clone() {
				seal(reader, entry.value.clone())
			}
		}
		ArrayNode(values) => {
			for item in values { seal(reader, item) }
		}
		_ => return
	}
}

// The byte offset after `count` scalars from the cursor.
fn scalar_offset(lex Lexer, count UInt) UInt {
	var pos = cursor(lex)
	var left = count

	while left > 0 and pos < lex.data.length() {
		pos += 1
		while lex.data.get_or(pos, 0) >= 128 and lex.data.get_or(pos, 0) < 192 {
			pos += 1
		}
		left -= 1
	}

	return pos
}

fn read_array(var reader Reader, depth UInt) Node! {
	advance(reader.lex)

	var values List[Node] = []
	space(reader.lex, multiline: true)

	while peek(reader.lex) != RIGHT_BRACKET {
		values.append(read_value(reader, depth + 1)?)
		space(reader.lex, multiline: true)
		if peek(reader.lex) == RIGHT_BRACKET { break }
		if advance(reader.lex) != COMMA {
			return error(reject(reader, "expected array comma"))
		}

		space(reader.lex, multiline: true)
	}

	advance(reader.lex)
	return ok(Node.ArrayNode(values))
}

// The `key = value` entries of an inline table, up to its closing brace.
fn inline_entries(var reader Reader, table, depth UInt) Void! {
	while true {
		key_value(reader, table, depth)?
		space(reader.lex, multiline: false)
		if peek(reader.lex) == RIGHT_BRACE { return ok() }
		if advance(reader.lex) != COMMA {
			return error(reject(reader, "expected inline table comma"))
		}
	}
}

fn read_inline_table(var reader Reader, depth UInt) Node! {
	advance(reader.lex)

	result := new_table(reader, explicit: true, dotted: false)
	space(reader.lex, multiline: false)
	if peek(reader.lex) != RIGHT_BRACE { inline_entries(reader, result, depth)? }
	advance(reader.lex)

	node := Node.TableNode(result)
	seal(reader, node.clone())
	return ok(node.clone())
}

// The value of a short plain decimal integer without sign, the common scalar, or null
// when the token is anything else.
fn small_decimal(data Bytes, start, end, sign UInt) Int? {
	if end < start + sign { return null }

	width := end - start - sign
	if width < 1 or width > 18 { return null }
	if width > 1 and data.get(start + sign).to_int() == 48 { return null }

	var number = 0
	var index = start + sign

	while index < end {
		digit := data.get(index).to_int() - 48
		if digit < 0 or digit > 9 { return null }

		number = number * 10 + digit
		index += 1
	}

	return number
}

// A space may separate date and time, but otherwise ends the token.
fn date_continues(lex Lexer, text String) Bool {
	return (
		date_valid(text) and peek(lex) == SPACE
		and byte_at(lex.data, scalar_offset(lex, 3)) == 58
	)
}

fn read_bare(var reader Reader, c Int) Node! {
	start := cursor(reader.lex)
	var end = start
	while not token_end(byte_at(reader.lex.data, end)) { end += 1 }

	sign UInt := if c == 45 or c == 43 { 1 } else { 0 }
	number := small_decimal(reader.lex.data, start, end, sign)

	if number != null {
		reader.lex.pos = end
		if c == 45 { return ok(Node.Leaf(Scalar.IntScalar(-number))) }

		return ok(Node.Leaf(Scalar.IntScalar(number)))
	}

	var text = slice_text(reader.lex, start, end)
	reader.lex.pos = end

	if date_continues(reader.lex, text) {
		end += 1
		while not token_end(byte_at(reader.lex.data, end)) { end += 1 }
		text = slice_text(reader.lex, start, end)
		reader.lex.pos = end
	}

	// Report token errors where the token starts, not where it ended.
	return ok(Node.Leaf(classify(reader.lex, text, start)?))
}

fn read_value(var reader Reader, depth UInt) Node! {
	allocate(reader)?
	budget(reader, depth)?
	space(reader.lex, multiline: false)

	c := peek(reader.lex)

	if c == DOUBLE_QUOTE or c == SINGLE_QUOTE {
		text := string_value(reader.lex, key: false)?
		return ok(Node.Leaf(Scalar.StringScalar(text)))
	}

	if c == LEFT_BRACKET { return read_array(reader, depth) }
	if c == LEFT_BRACE { return read_inline_table(reader, depth) }

	return read_bare(reader, c)
}

// Returns the byte offset of the first ASCII control character other than tab and
// newline, or null if none occur.
fn find_control_byte(data Bytes) UInt? {
	for i in 0..data.length() {
		b := data[i]
		if (b <= 8) or (b >= 11 and b <= 31) or b == 127 { return i }
	}

	return null
}

// TOML permits CR only as part of CRLF. Reports the first offending scalar at its own
// line and column.
fn check_control_bytes(data Bytes) Void! {
	bad := find_control_byte(data)
	if bad == null { return ok() }

	place := locate(data, bad)
	reason := if data[bad] == 13 { "bare carriage return" } else { "invalid control character" }
	return error(toml_invalid(line: place[0], column: place[1], reason: reason))
}

// Descends through the intermediate tables of a header path.
fn descend(var reader Reader, root UInt, keys List[String]) UInt! {
	var parent = root
	var index UInt = 0

	while index + 1 < keys.length() {
		parent = child(
			reader: reader, parent: parent, key: (keys[index].clone()), dotted: false
		)?
		index += 1
	}

	return ok(parent)
}

// The new table that `[[key]]` appends to the table array under `parent`.
fn array_header(var reader Reader, parent UInt, key String) UInt! {
	allocate(reader)?

	next := new_table(reader, explicit: true, dotted: false)
	append_table(reader: reader, parent: parent, key: key.clone(), next: next)?
	return ok(next)
}

// The table `[key]` opens under `parent`, which must not have been defined before.
fn table_header(var reader Reader, parent UInt, key String) UInt! {
	current := child(reader: reader, parent: parent, key: key.clone(), dotted: false)?
	var state = flags(reader, current).clone()
	if state.explicit or state.dotted {
		return error(reject(reader, "table already defined"))
	}

	state.explicit = true
	store_flags(reader, current, state)
	return ok(current)
}

// Reads a `[a.b]` or `[[a.b]]` header and returns the table it selects.
fn read_header(var reader Reader, root UInt) UInt! {
	advance(reader.lex)

	array := peek(reader.lex) == LEFT_BRACKET
	if array { advance(reader.lex) }

	keys := key_path(reader.lex)?
	close_header(reader, array)?

	parent := descend(reader, root, keys)?
	key := keys.last().clone() or ""
	if flags(reader, parent).sealed {
		return error(reject(reader, "inline table is closed"))
	}

	reader.depth = keys.length() + 1

	table := open_header_table(reader, parent, key, array)?
	budget(reader, reader.depth)?
	return ok(table)
}

// Consumes the `]` or `]]` that ends a header.
fn close_header(var reader Reader, array Bool) Void! {
	if advance(reader.lex) != RIGHT_BRACKET {
		return error(reject(reader, "expected closing table bracket"))
	}
	if array and advance(reader.lex) != RIGHT_BRACKET {
		return error(reject(reader, "expected closing table bracket"))
	}
}

// Creates the table or array element a header names; an array element is one deeper.
fn open_header_table(var reader Reader, parent UInt, key String, array Bool) UInt! {
	if not array { return table_header(reader, parent, key) }

	table := array_header(reader, parent, key)?
	reader.depth += 1
	return ok(table)
}

// Consumes the blanks, comment and newline that end a line.
fn end_of_line(var reader Reader) Void! {
	space(reader.lex, multiline: false)
	if peek(reader.lex) == HASH {
		while peek(reader.lex) >= 0 and peek(reader.lex) != NEWLINE {
			advance(reader.lex)
		}
	}
	if peek(reader.lex) >= 0 and advance(reader.lex) != NEWLINE {
		return error(reject(reader, "unexpected trailing text"))
	}
}

fn finish(move reader Reader) Document {
	return reader.doc
}

// Reads a whole document whose CRLF line endings are already normalized. A null limit
// adds no budget.
export fn read_document(move data Bytes, max_depth, max_values UInt?) Document! {
	check_control_bytes(data)?

	var reader = Reader(
		lex: Lexer(data: data, pos: 0), depth: 1, values: 0, tables: [],
		doc: Document(entries: [], arrays: [], root: 0), max_depth: max_depth,
		max_values: max_values
	)
	allocate(reader)?

	root := new_table(reader, explicit: true, dotted: false)
	reader.doc.root = root

	var current = root

	while true {
		space(reader.lex, multiline: true)
		if peek(reader.lex) < 0 { break }

		if peek(reader.lex) == LEFT_BRACKET {
			current = read_header(reader, root)?
		} else {
			key_value(reader, current, reader.depth)?
		}

		end_of_line(reader)?
	}

	return ok(finish(reader))
}
