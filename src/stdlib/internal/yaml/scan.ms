import (
	Bytes from "@std/bytes.ms",

	count_of from "@std/internal/abi/c.ms",
	malformed_at, signed, within from "@std/internal/runtime/errors.ms",
	place_of, utf8_width from "@std/internal/text/utf8.ms",
)

// Shared parser state, cursor primitives and error builders for the YAML parser.
// Nothing here mentions `YamlValue`, so the line, scalar and structure modules can use
// it freely.

// No source row: a Context row field that is not set.
export NO_ROW UInt := 18446744073709551615

export type Context {
	lines List[String]
	final_break Bool
	index, values UInt
	sizes Map[String, UInt]
	max_depth, max_values UInt?
	// Prefixes declared by %TAG directives, keyed by handle (`!`, `!!`, `!name!`).
	tag_handles Map[String, String] = Map[String, String]()
	// Whether the document just read ended with an explicit `...` marker.
	explicit_end Bool = false
	// Diagnostic projection for virtual lines (a line rewritten or split during
	// parsing): these shift reported line and column numbers back to the source;
	// parsing continues to use the same bases.
	split_line, shift_row UInt = NO_ROW
	shift_column Int = 0
}

type SourcePosition {
	line UInt
	column Int
}

// A cursor over the text of one flow value.
export type Flow {
	text String
	pos, line UInt
	delimited Bool
	column Int = 1
	// Byte offsets where stripped comments terminate an already-started plain leaf.
	stops List[UInt] = []
	next_stop UInt = 0
	// A `!!str` or `!` tag on the next plain leaf keeps its text a string.
	force_string Bool = false
}

// YAML separates tokens with only space and tab; Unicode spaces such as U+00A0 are
// scalar content.
export fn blank(code Int) Bool {
	return code == 32 or code == 9
}

// `text` without leading spaces and tabs, borrowed from `text`.
export fn blank_trim_start_view(hold text &String) &String {
	count := text.length()
	var from UInt = 0
	while from < count and blank(text.scalar_at(from, default: 0)) {
		from += 1
	}
	return text.view(from, count)
}

// `text` without trailing spaces and tabs, borrowed from `text`.
fn blank_trim_end_view(hold text &String) &String {
	var end = text.length()
	while end > 0 and blank(text.scalar_at(end - 1, default: 0)) {
		end -= 1
	}
	return text.view(0, end)
}

// `text` without leading and trailing spaces and tabs, borrowed from `text`.
export fn blank_trim_view(hold text &String) &String {
	return blank_trim_end_view(blank_trim_start_view(text))
}

// `text` without leading spaces and tabs.
export fn blank_trim_start(text &String) String {
	return blank_trim_start_view(text).clone()
}

// `text` without trailing spaces and tabs.
export fn blank_trim_end(text &String) String {
	return blank_trim_end_view(text).clone()
}

// `text` without leading and trailing spaces and tabs.
export fn blank_trim(text &String) String {
	return blank_trim_view(text).clone()
}

export fn exceeded() Error {
	return Error("YAML limit exceeded", kind: "EOVERFLOW")
}

// Counts an alias expansion against the value budget before the aliased value is
// copied, so nested aliases cannot grow exponentially ahead of the limit.
export fn charge(var context &Context, size UInt) Void! {
	context.values += size
	if not within(context.values, context.max_values) { return error(exceeded()) }
}

export fn count(var context &Context, depth UInt) Void! {
	if not within(depth, context.max_depth) { return error(exceeded()) }

	context.values += 1
	if not within(context.values, context.max_values) { return error(exceeded()) }
}

export fn source_line(context &Context, row UInt) UInt {
	if context.split_line != NO_ROW and row > context.split_line { return row }
	return row + 1
}

export fn source_column(context &Context, row UInt, column Int) Int {
	var result = column
	if context.split_line != NO_ROW and row == context.split_line + 1 { result += 4 }
	if row == context.shift_row { result += context.shift_column }
	return result
}

// A malformed-input error at a one-based source position.
export fn yaml_invalid(line UInt, column Int, reason &String) Error {
	return malformed_at("YAML", signed(line), column, reason)
}

// An error for syntax this configuration parser does not support.
export fn yaml_unsupported(line UInt, reason String) Error {
	return Error(
		f"YAML {line}: {reason}", kind: "ENOTSUP",
		details: {"line": line.to_string(), "reason": reason}
	)
}

// The error for a collection used as a mapping key, on source line `line`.
export fn collection_key(line UInt) Error {
	return yaml_unsupported(line, "mapping keys must be scalars, not a collection")
}

export fn invalid(context &Context, reason &String) Error {
	return yaml_invalid(
		line: source_line(context, context.index),
		column: source_column(context, context.index, 1), reason: reason
	)
}

// A byte position as a column or indentation.
export fn col_of(position UInt) Int {
	return position.to_int() or 0
}

export fn advance(var flow &Flow) String {
	if flow.pos >= flow.text.length() { return "" }

	width := utf8_width(flow.text.scalar_at(flow.pos, default: 0))
	c := flow.text.slice(flow.pos, flow.pos + width)
	flow.pos += width
	return c
}

// The scalar value at the cursor, or 0 at the end.
export fn cur(flow &Flow) Int {
	return flow.text.scalar_at(flow.pos, default: 0)
}

export fn step(var flow &Flow) Int {
	if flow.pos >= flow.text.length() { return 0 }

	code := flow.text.scalar_at(flow.pos, default: 0)
	flow.pos += utf8_width(code)
	return code
}

export fn flow_space(var flow &Flow) Void {
	while true {
		code := cur(flow)
		if code != 32 and code != 9 and code != 10 { break }

		flow.pos += 1
	}
}

export fn flow_position(flow &Flow, cursor UInt) SourcePosition {
	p := place_of(flow.text.view_bytes(), cursor.min(flow.text.length()))
	breaks := (p.line - 1).to_uint64() or 0
	return SourcePosition(
		line: flow.line + breaks,
		column: if breaks == 0 { flow.column + p.column - 1 } else { p.column }
	)
}

export fn flow_invalid(flow &Flow, reason &String, cursor UInt?) Error {
	position := flow_position(flow, cursor or flow.pos)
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

// The result of a structure scan. `marker` is the offset of the requested marker, or
// null when the scan reached the end first. `closed` is meaningful only in that case:
// it is true when no quote or flow collection is left open.
type StructureScan {
	closed Bool
	marker UInt?
}

// State shared by consecutive physical lines of a flow value.
export type StructureState {
	index UInt = 0
	quote Int = 0
	depth UInt = 0
	node_start Bool = true
	json_node, tag Bool = false
}

// The number of spaces, tabs and line feeds just before the cursor.
export fn blank_before(flow &Flow) UInt {
	var trailing UInt = 0

	while trailing < flow.pos {
		code := flow.text.scalar_at(flow.pos - trailing - 1, default: 0)
		if code != 32 and code != 9 and code != 10 { break }

		trailing += 1
	}

	return trailing
}

// Line-level scanning for the YAML parser: structure scanning of quoted and flow text,
// comment and mapping-colon boundaries, per-line classification and block markers.

// Marks a scan step that found nothing to report; no offset equals it.
KEEP_GOING UInt := 18446744073709551615

fn byte_or_zero(data &Bytes, at UInt) Int {
	if at < data.length() { return data[at].to_int() }
	return 0
}

fn structure_delimiter(code Int) Bool {
	return (
		code == 32 or code == 9 or code == 10 or code == 44 or code == 91 or code == 93
		or code == 123 or code == 125
	)
}

fn is_quote(code Int) Bool {
	return code == 34 or code == 39
}

fn is_open(code Int) Bool {
	return code == 91 or code == 123
}

fn is_close(code Int) Bool {
	return code == 93 or code == 125
}

// Whether a byte is a space, tab, line feed or the end (zero).
fn blank_or_end(code Int) Bool {
	return code == 0 or code == 32 or code == 9 or code == 10
}

// Moves past the rest of a tag started by `!<` and reports whether its `>` was found.
fn finish_tag(data &Bytes, var scan &StructureState) Bool {
	while scan.index < data.length() and data[scan.index] != b'>' { scan.index += 1 }
	if scan.index == data.length() { return false }

	scan.tag = false
	scan.index += 1
	return true
}

// Moves past one byte of a quoted scalar.
fn scan_quoted(data &Bytes, var scan &StructureState) Void {
	c := data[scan.index].to_int()
	next := byte_or_zero(data, scan.index + 1)

	if c == 92 and scan.quote == 34 {
		scan.index += 1
	} else if c == scan.quote {
		if scan.quote == 39 and next == 39 {
			scan.index += 1
		} else {
			scan.quote = 0
			scan.json_node = true
		}
	}

	scan.index += 1
}

// Moves past an anchor, alias or tag at the start of a node.
fn scan_property(data &Bytes, var scan &StructureState, c, next Int) Void {
	scan.index += 1

	if c == 33 and next == 60 {
		while scan.index < data.length() and data[scan.index] != b'>' {
			scan.index += 1
		}

		if scan.index < data.length() {
			scan.index += 1
		} else {
			scan.tag = true
		}
	} else {
		while (
			scan.index < data.length()
			and not structure_delimiter(data[scan.index].to_int())
		) {
			scan.index += 1
		}
	}

	scan.json_node = false
}

// Handles a byte that may open a node: a quote, a bracket or a block indicator.
fn open_node(var scan &StructureState, c, next Int) Bool {
	if is_quote(c) {
		scan.quote = c
		scan.node_start = false
		scan.json_node = false
		return true
	}

	if is_open(c) {
		scan.depth += 1
		scan.json_node = false
		return true
	}

	if (c == 45 or c == 63) and blank_or_end(next) {
		scan.json_node = false
		return true
	}

	return false
}

// Handles a closing bracket or a comma inside a flow collection.
fn in_collection(var scan &StructureState, c Int) Bool {
	if is_close(c) {
		scan.depth -= 1
		scan.node_start = false
		scan.json_node = true
		return true
	}

	if c == 44 {
		scan.node_start = true
		scan.json_node = false
		return true
	}

	return false
}

// Updates the state for any other byte than a comment, property or colon.
fn scan_structural(var scan &StructureState, c, next Int) Void {
	if scan.node_start and open_node(scan, c, next) { return }
	if scan.depth > 0 and in_collection(scan, c) { return }

	if c != 32 and c != 9 and c != 10 {
		scan.node_start = false
		scan.json_node = false
	}
}

// Handles a colon, which is a mapping colon when it follows a JSON-like node or a
// blank.
fn scan_colon(var scan &StructureState, next Int, target &String) UInt {
	if scan.json_node or separates_colon(next, scan.depth > 0) {
		if target == ":" and scan.depth == 0 { return scan.index }

		scan.node_start = true
	} else {
		scan.node_start = false
	}

	scan.json_node = false
	scan.index += 1
	return KEEP_GOING
}

// Handles a comment, which ends at the next line feed, or returns its offset when the
// target is a comment.
fn scan_comment(data &Bytes, var scan &StructureState, target &String) UInt {
	if target == "#" { return scan.index }

	while scan.index < data.length() and data[scan.index] != b'\n' { scan.index += 1 }
	scan.node_start = true
	scan.json_node = false
	return KEEP_GOING
}

// Whether a `#` at the cursor starts a comment: at the start or after a blank.
fn comment_start(data &Bytes, scan &StructureState) Bool {
	if scan.index == 0 { return true }

	before := data[scan.index - 1]
	return before == b' ' or before == b'\t' or before == b'\n'
}

// One step outside a quote: returns the byte offset of the requested marker, or
// `KEEP_GOING`.
fn scan_token(data &Bytes, var scan &StructureState, target &String) UInt {
	c := data[scan.index].to_int()
	next := byte_or_zero(data, scan.index + 1)
	if c == 35 and comment_start(data, scan) { return scan_comment(data, scan, target) }

	if scan.node_start and (c == 38 or c == 33) {
		scan_property(data, scan, c, next)
		return KEEP_GOING
	}

	if c == 58 { return scan_colon(scan, next, target) }

	scan_structural(scan, c, next)
	scan.index += 1
	return KEEP_GOING
}

// Runs the scan to the first `target` marker (`:` or `#`) outside quotes and flow
// collections, returning its byte offset or null.
fn scan_run(data &Bytes, var scan &StructureState, target &String) UInt? {
	while scan.index < data.length() {
		if scan.tag {
			if not finish_tag(data, scan) { break }

			continue
		}

		if scan.quote != 0 {
			scan_quoted(data, scan)
			continue
		}

		found := scan_token(data, scan, target)
		if found != KEEP_GOING { return found }
	}

	return null
}

fn scan_structure(text, target &String) StructureScan {
	var state = StructureState()
	return scan_structure_part(text, target, state)
}

// Scans quoted and flow nodes, treating quotes and brackets inside plain text as
// ordinary characters. `state` carries over between consecutive lines of one value.
export fn scan_structure_part(
	text, target &String, var state &StructureState
) StructureScan {
	state.index = 0

	marker := scan_run(text.view_bytes(), state, target)
	if marker != null { return StructureScan(marker: marker, closed: false) }

	return StructureScan(closed: state.quote == 0 and state.depth == 0)
}

fn quoted_or_nested(text &String) Bool {
	return text.contains_any("\"'[{")
}

// Whether the colon at offset `at` is part of an anchor or alias name (the word it ends
// starts with `&` or `*`; such a name runs to a blank), so it is not a mapping colon.
fn names_node(text &String, at UInt) Bool {
	// Quoted or bracketed text is scanned structurally, where a blank can sit inside
	// it.
	if quoted_or_nested(text) { return false }

	var start UInt = at

	while start > 0 {
		before := text.scalar_at(start - 1, default: 32)
		if before == 32 or before == 9 { break }

		start -= 1
	}

	first := text.scalar_at(start, default: 0)
	return first == 38 or first == 42
}

// Whether the marker at offset `at` counts: a colon followed by a blank or the end, or
// a
// `#` at the start of the text or after a blank.
fn marker_applies(text &String, at UInt, colon Bool) Bool {
	if colon {
		after := text.scalar_at(at + 1, -1)
		return (
			(after == -1 or after == 32 or after == 9 or after == 10)
			and not names_node(text, at)
		)
	}

	if at == 0 { return true }

	before := text.scalar_at(at - 1, -1)
	return before == 32 or before == 9 or before == 10
}

// The offset of the first marker in text with no quotes or brackets, or null. With
// `colon`, the marker is a `:` followed by a blank or the end; otherwise it is a `#`
// at the start of the text or after a blank.
fn plain_boundary(text &String, colon Bool) UInt? {
	marker := if colon { ":" } else { "#" }
	var offset UInt = 0

	while true {
		rest := text.view(offset, text.length())
		found := rest.index_of(marker)
		if found == null { return null }

		// A marker is one ASCII byte; a byte before it inside a longer scalar is no
		// blank.
		at := offset + found
		if marker_applies(text, at, colon) { return at }

		offset = at + 1
	}
}

// The offset of the first mapping colon (with `colon`) or comment `#` outside quoted
// and flow values, or null.
export fn boundary(text &String, colon Bool) UInt? {
	// Without the marker nothing can match; without quotes or brackets the first
	// candidate decides.
	if colon and not text.contains(":") { return null }
	if not colon and not text.contains("#") { return null }
	if not quoted_or_nested(text) { return plain_boundary(text, colon) }

	// The first candidate also decides when no quote or bracket precedes it.
	first := plain_boundary(text, colon)
	if first == null { return null }
	if not quoted_or_nested(text.slice(0, first)) { return first }

	return scan_structure(text, if colon { ":" } else { "#" }).marker
}

// Whether `text` leaves no quote or flow collection open. An open one continues on the
// next physical line.
export fn complete(text &String) Bool {
	if not quoted_or_nested(text) { return true }
	return scan_structure(text, "").closed
}

export fn uncomment(text &String) String {
	index := boundary(text, colon: false)

	if index == null {
		if not (text.ends_with(" ") or text.ends_with("\t")) { return text.clone() }
		if not complete(text) { return text.clone() }

		return blank_trim_end_view(text).clone()
	}

	return blank_trim_end_view(text.view(0, index)).clone()
}

export fn indent(text &String) Int {
	var result = 0
	while text.scalar_at(count_of(result), default: 0) == 32 { result += 1 }
	return result
}

fn word_prefix(text, prefix &String) Bool {
	if not text.starts_with(prefix) { return false }

	next := text.scalar_at(prefix.length(), default: 0)
	return next == 0 or next == 32 or next == 9
}

// A document start or end marker at column zero cannot be node content.
export fn document_marker(text &String) Bool {
	return word_prefix(text, "---") or word_prefix(text, "...")
}

// A document-start marker followed by a space or tab, so content may follow on its
// line.
export fn inline_start(text &String) Bool {
	return text.starts_with("---") and blank(text.scalar_at(3, default: 0))
}

export fn sequence(text &String) Bool {
	return indicator(text, 45)
}

// Whether `text` opens an explicit mapping key: `?` alone or followed by a blank.
export fn explicit_key(text &String) Bool {
	return indicator(text, 63)
}

// Whether `text` starts with the indicator `code` followed by a blank or the end.
export fn indicator(text &String, code Int) Bool {
	if text.scalar_at(0, default: 0) != code { return false }

	second := text.scalar_at(1, default: 0)
	return second == 0 or second == 32 or second == 9
}

// The indentation of a line. A tab after it is separation, allowed before a scalar or a
// flow collection but not before a block sequence entry, key or explicit key.
export fn indentation(context &Context, text &String) Int! {
	spaces := indent(text)

	if text.scalar_at(count_of(spaces), -1) == 9 {
		rest := blank_trim_start(text)
		if (
			rest != ""
			and (
				sequence(rest) or rest.starts_with("?")
				or boundary(rest, colon: true) != null
			)
		) {
			return error(invalid(context, "tabs cannot indent YAML"))
		}
	}

	return ok(spaces)
}

// Whether a scalar starts a flow collection, quote, anchor, alias or tag.
fn node_lead(code Int) Bool {
	return code == 42 or code == 38 or code == 33 or is_quote(code) or is_open(code)
}

// Whether a value starting with this scalar is a flow collection, quote, anchor, alias
// or tag (or, with `blank`, whitespace) rather than a plain scalar.
export fn structured_lead(code Int, blank Bool = false) Bool {
	if blank and (code == 32 or code == 9 or code == 10) { return true }
	return node_lead(code)
}

// Advances past blank lines and comment-only lines.
export fn skip(var context &Context) Void {
	while context.index < context.lines.length() {
		line := blank_trim_start(context.lines[context.index])
		if line != "" and not line.starts_with("#") { break }

		context.index += 1
	}
}
