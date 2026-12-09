// Shared parser state, cursor primitives and error builders for the YAML parser.
// Nothing here mentions `YamlValue`, so the line, scalar and structure modules can use
// it freely.

export type Context {
	lines List[String]
	final_break Bool
	index, values Int
	sizes Map[String, Int]
	/*
    Per-line facts computed once from the document bytes. A simple line is ASCII with no
    control character (so no tab), quote, bracket, brace or `#`, no trailing space and no
    leading `?`, so its comment-free text, indentation and mapping colon need no
    character-by-character scan. `blank` marks lines of spaces only, `dash` marks simple
    lines that start a sequence entry, `ind` is the indentation, and `col` is the offset of
    the mapping colon (-1 for none).
    */
	simple List[Bool]
	blank List[Bool]
	dash List[Bool]
	ind List[Int]
	col List[Int]
	max_depth, max_values Int?
	// Prefixes declared by %TAG directives, keyed by handle (`!`, `!!`, `!name!`).
	tag_handles Map[String, String] = Map[String, String]()
	// Whether the document just read ended with an explicit `...` marker.
	explicit_end Bool = false
	// Whether the document just read had no `---` marker and no content: no document at
	// all.
	absent_document Bool = false
	// Diagnostic projection for virtual lines (a line rewritten or split during
	// parsing): these shift reported line and column numbers back to the source;
	// parsing continues to use the same bases.
	split_line, shift_row Int = -1
	shift_column Int = 0
}

export type SourcePosition {
	line, column Int
}

// A cursor over the text of one flow value.
export type Flow {
	text String
	pos, line Int
	delimited Bool
	column Int = 1
	// Byte offsets where stripped comments terminate an already-started plain leaf.
	stops List[Int] = []
	next_stop Int = 0
	// A `!!str` or `!` tag on the next plain leaf keeps its text a string.
	force_string Bool = false
}

// YAML separates tokens with only space and tab; Unicode spaces such as U+00A0 are
// scalar content.
export fn blank(code Int) Bool {
	return code == 32 or code == 9
}

// `text` without leading spaces and tabs, borrowed from `text`.
export fn blank_trim_start_view(hold text String) &String {
	count := text.length()
	var from = 0
	while from < count and blank(text.scalar_at(from, default: 0)) {
		from += 1
	}
	return text.view(from, count)
}

// `text` without trailing spaces and tabs, borrowed from `text`.
export fn blank_trim_end_view(hold text String) &String {
	var end = text.length()
	while end > 0 and blank(text.scalar_at(end - 1, default: 0)) {
		end -= 1
	}
	return text.view(0, end)
}

// `text` without leading and trailing spaces and tabs, borrowed from `text`.
export fn blank_trim_view(hold text String) &String {
	count := text.length()
	var from = 0
	while from < count and blank(text.scalar_at(from, default: 0)) {
		from += 1
	}

	var end = count
	while end > from and blank(text.scalar_at(end - 1, default: 0)) {
		end -= 1
	}
	return text.view(from, end)
}

// `text` without leading spaces and tabs.
export fn blank_trim_start(text String) String {
	return blank_trim_start_view(text).clone()
}

// `text` without trailing spaces and tabs.
export fn blank_trim_end(text String) String {
	return blank_trim_end_view(text).clone()
}

// `text` without leading and trailing spaces and tabs.
export fn blank_trim(text String) String {
	return blank_trim_view(text).clone()
}

export fn within(value Int, limit Int?) Bool {
	maximum := limit
	if maximum != null { return value <= maximum }

	return true
}

fn exceeded() Error {
	return Error("YAML limit exceeded", kind: "EOVERFLOW")
}

// Counts an alias expansion against the value budget before the aliased value is
// copied, so nested aliases cannot grow exponentially ahead of the limit.
export fn charge(var context Context, size Int) Void! {
	context.values += size
	if not within(context.values, context.max_values) { return error(exceeded()) }
}

export fn count(var context Context, depth Int) Void! {
	if not within(depth, context.max_depth) { return error(exceeded()) }

	context.values += 1
	if not within(context.values, context.max_values) { return error(exceeded()) }
}

export fn source_line(context Context, row Int) Int {
	if context.split_line >= 0 and row > context.split_line { return row }
	return row + 1
}

export fn source_column(context Context, row, column Int) Int {
	var result = column
	if context.split_line >= 0 and row == context.split_line + 1 { result += 4 }
	if row == context.shift_row { result += context.shift_column }
	return result
}

// A malformed-input error at a one-based source position.
export fn yaml_invalid(line, column Int, reason String) Error {
	return Error(
		f"YAML {line}:{column}: {reason}",
		kind: "EBADMSG",
		details: {
			"line": line.to_string(), "column": column.to_string(),
			"reason": reason.clone()
		},
	)
}

// An error for syntax this configuration parser does not support.
export fn yaml_unsupported(line Int, reason String) Error {
	return Error(
		f"YAML {line}: {reason}", kind: "ENOTSUP",
		details: {"line": line.to_string(), "reason": reason.clone()}
	)
}

// The error for a collection used as a mapping key, on source line `line`.
export fn collection_key(line Int) Error {
	return yaml_unsupported(line, "mapping keys must be scalars, not a collection")
}

export fn invalid(context Context, reason String) Error {
	return yaml_invalid(
		line: source_line(context, context.index),
		column: source_column(context, context.index, 1), reason: reason
	)
}

export fn utf8_width(code Int) Int {
	if code < 128 { return 1 }
	if code < 2048 { return 2 }
	if code < 65536 { return 3 }

	return 4
}

export fn peek(flow Flow) String {
	if flow.pos >= flow.text.length() { return "" }

	code := flow.text.scalar_at(flow.pos, default: 0)
	return flow.text.slice(flow.pos, flow.pos + utf8_width(code))
}

export fn advance(var flow Flow) String {
	if flow.pos >= flow.text.length() { return "" }

	width := utf8_width(flow.text.scalar_at(flow.pos, default: 0))
	c := flow.text.slice(flow.pos, flow.pos + width)
	flow.pos += width
	return c
}

// The scalar value at the cursor, or 0 at the end.
export fn cur(flow Flow) Int {
	if flow.pos >= flow.text.length() { return 0 }
	return flow.text.scalar_at(flow.pos, default: 0)
}

export fn step(var flow Flow) Int {
	if flow.pos >= flow.text.length() { return 0 }

	code := flow.text.scalar_at(flow.pos, default: 0)
	flow.pos += utf8_width(code)
	return code
}

export fn flow_space(var flow Flow) Void {
	while true {
		code := cur(flow)
		if code != 32 and code != 9 and code != 10 { break }

		flow.pos += 1
	}
}

// The source line and column of byte offset `cursor` in `text`, which starts at `line`
// and `column`. Called only to build errors, so valid input needs no position scan.
export fn cursor_position(text String, cursor, line, column Int) SourcePosition {
	var breaks = 0
	var width = 0
	var at = 0
	limit := text.length()

	while at < cursor and at < limit {
		code := text.scalar_at(at, default: 0)

		if code == 10 {
			breaks += 1
			width = 0
		} else {
			width += 1
		}

		at += utf8_width(code)
	}

	return SourcePosition(
		line: line + breaks,
		column: if breaks == 0 { column + width } else { width + 1 }
	)
}

export fn flow_position(flow Flow, cursor Int) SourcePosition {
	return cursor_position(flow.text, cursor, flow.line, flow.column)
}

export fn flow_invalid(flow Flow, reason String, cursor Int = -1) Error {
	position := flow_position(flow, if cursor < 0 { flow.pos } else { cursor })
	return yaml_invalid(line: position.line, column: position.column, reason: reason)
}

// Whether the character following a colon ends a plain scalar in this context.
export fn separates_colon(next Int, delimited Bool) Bool {
	if next == 0 or next == 9 or next == 10 or next == 32 { return true }
	return delimited and flow_indicator(next)
}

// Whether `code` is one of the flow collection delimiters `,[]{}`.
export fn flow_indicator(code Int) Bool {
	return code == 44 or code == 91 or code == 93 or code == 123 or code == 125
}

// The result of a structure scan. `marker` is the offset of the requested marker, or -1
// when the scan reached the end first. `closed` is meaningful only in that case: it is
// true when no quote or flow collection is left open.
export type StructureScan {
	marker Int
	closed Bool
}

// State shared by consecutive physical lines of a flow value.
export type StructureState {
	quote, depth Int = 0
	node_start Bool = true
	json_node, tag Bool = false
}

// The number of spaces, tabs and line feeds just before the cursor.
export fn blank_before(flow Flow) Int {
	var trailing = 0

	while flow.pos - trailing > 0 {
		code := flow.text.scalar_at(flow.pos - trailing - 1, default: 0)
		if code != 32 and code != 9 and code != 10 { break }

		trailing += 1
	}

	return trailing
}
