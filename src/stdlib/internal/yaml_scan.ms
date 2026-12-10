// Line-level scanning for the YAML parser: structure scanning of quoted and flow text,
// comment and mapping-colon boundaries, per-line classification and block markers.

import (
	Bytes from "@std/bytes.ms",

	count_of from "@std/internal/c_int.ms",
	Context,
	StructureScan,
	StructureState,
	blank_trim_end_view,
	blank_trim_start,
	col_of,
	invalid,
	separates_colon from "@std/internal/yaml_base.ms",
	byte_at_scalar from "@std/internal/yaml_scalar.ms",
)

// Marks a scan step that found nothing to report; no offset equals it.
KEEP_GOING UInt := 18446744073709551615

// A scan over the scalar values of one text, with the state that carries over between
// consecutive lines of one flow value.
type Scanner {
	chars List[Int]
	index UInt = 0
	quote Int = 0
	depth UInt = 0
	node_start Bool = true
	json_node, tag Bool = false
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

// Whether a scalar is a space, tab, line feed or the end (zero).
fn blank_or_end(code Int) Bool {
	return code == 0 or code == 32 or code == 9 or code == 10
}

// Moves past the rest of a tag started by `!<` and reports whether its `>` was found.
fn finish_tag(var scan &Scanner) Bool {
	while scan.index < scan.chars.length() and scan.chars[scan.index] != 62 {
		scan.index += 1
	}
	if scan.index == scan.chars.length() { return false }

	scan.tag = false
	scan.index += 1
	return true
}

// Moves past one character of a quoted scalar.
fn scan_quoted(var scan &Scanner) Void {
	c := scan.chars[scan.index]
	next := scan.chars.get_or(scan.index + 1, 0)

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
fn scan_property(var scan &Scanner, c, next Int) Void {
	scan.index += 1

	if c == 33 and next == 60 {
		while scan.index < scan.chars.length() and scan.chars[scan.index] != 62 {
			scan.index += 1
		}

		if scan.index < scan.chars.length() {
			scan.index += 1
		} else {
			scan.tag = true
		}
	} else {
		while (
			scan.index < scan.chars.length()
			and not structure_delimiter(scan.chars[scan.index])
		) {
			scan.index += 1
		}
	}

	scan.json_node = false
}

// Handles a scalar that may open a node: a quote, a bracket or a block indicator.
fn open_node(var scan &Scanner, c, next Int) Bool {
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
fn in_collection(var scan &Scanner, c Int) Bool {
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

// Updates the state for any other scalar than a comment, property or colon.
fn scan_structural(var scan &Scanner, c, next Int) Void {
	if scan.node_start and open_node(scan, c, next) { return }
	if scan.depth > 0 and in_collection(scan, c) { return }

	if c != 32 and c != 9 and c != 10 {
		scan.node_start = false
		scan.json_node = false
	}
}

// Handles a colon, which is a mapping colon when it follows a JSON-like node or a
// blank.
fn scan_colon(var scan &Scanner, next Int, target &String) UInt {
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
fn scan_comment(var scan &Scanner, target &String) UInt {
	if target == "#" { return scan.index }

	while scan.index < scan.chars.length() and scan.chars[scan.index] != 10 {
		scan.index += 1
	}
	scan.node_start = true
	scan.json_node = false
	return KEEP_GOING
}

// Whether a `#` at the cursor starts a comment: at the start or after a blank.
fn comment_start(scan &Scanner) Bool {
	if scan.index == 0 { return true }

	before := scan.chars[scan.index - 1]
	return before == 32 or before == 9 or before == 10
}

// One step outside a quote: returns the offset of the requested marker, or
// `KEEP_GOING`.
fn scan_token(var scan &Scanner, target &String) UInt {
	c := scan.chars[scan.index]
	next := scan.chars.get_or(scan.index + 1, 0)
	if c == 35 and comment_start(scan) { return scan_comment(scan, target) }

	if scan.node_start and (c == 38 or c == 33) {
		scan_property(scan, c, next)
		return KEEP_GOING
	}

	if c == 58 { return scan_colon(scan, next, target) }

	scan_structural(scan, c, next)
	scan.index += 1
	return KEEP_GOING
}

// Runs the scan to the first `target` marker (`:` or `#`) outside quotes and flow
// collections, returning its scalar offset or null.
fn scan_run(var scan &Scanner, target &String) UInt? {
	while scan.index < scan.chars.length() {
		if scan.tag {
			if not finish_tag(scan) { break }

			continue
		}

		if scan.quote != 0 {
			scan_quoted(scan)
			continue
		}

		found := scan_token(scan, target)
		if found != KEEP_GOING { return found }
	}

	return null
}

export fn scan_structure(text, target &String) StructureScan {
	var state = StructureState()
	return scan_structure_part(text, target, state)
}

// Scans quoted and flow nodes, treating quotes and brackets inside plain text as
// ordinary characters. `state` carries over between consecutive lines of one value.
export fn scan_structure_part(
	text, target &String, var state &StructureState
) StructureScan {
	var scan = Scanner(
		chars: text.scalar_values(), quote: state.quote, depth: state.depth,
		node_start: state.node_start, json_node: state.json_node, tag: state.tag
	)
	marker := scan_run(scan, target)
	state = StructureState(
		scan.quote, scan.depth, scan.node_start, scan.json_node, scan.tag
	)
	if marker != null { return StructureScan(marker: marker, closed: false) }

	return StructureScan(closed: scan.quote == 0 and scan.depth == 0)
}

export fn quoted_or_nested(text &String) Bool {
	return (
		text.contains("\"") or text.contains("'") or text.contains("[")
		or text.contains("{")
	)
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

	marker := scan_structure(text, if colon { ":" } else { "#" }).marker
	if marker == null { return null }

	return byte_at_scalar(text, marker)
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

// A document start or end marker at column zero cannot be node content.
export fn document_marker(text &String) Bool {
	first := text.scalar_at(0, default: 0)
	if first != 45 and first != 46 { return false }

	return (
		text == "---" or text.starts_with("--- ") or text.starts_with("---\t")
		or text == "..." or text.starts_with("... ") or text.starts_with("...\t")
	)
}

// A document-start marker followed by a space or tab, so content may follow on its
// line.
export fn inline_start(text &String) Bool {
	return text.starts_with("--- ") or text.starts_with("---\t")
}

export fn sequence(text &String) Bool {
	if text.scalar_at(0, default: 0) != 45 { return false }
	return (text == "-" or text.starts_with("- ") or text.starts_with("-\t"))
}

// Whether `text` opens an explicit mapping key: `?` alone or followed by a blank.
export fn explicit_key(text &String) Bool {
	if text.scalar_at(0, default: 0) != 63 { return false }
	return (text == "?" or text.starts_with("? ") or text.starts_with("?\t"))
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

// Whether a byte cannot appear in a simple line: a control, non-ASCII, quote, bracket
// or comment byte.
fn complex_byte(b UInt8) Bool {
	if b < 32 or b >= 127 { return true }
	return b == 35 or b == 34 or b == 39 or b == 91 or b == 93 or b == 123 or b == 125
}

// Whether the byte at `at` is a colon followed by a space or the end of the line.
fn key_colon(data &Bytes, at, end UInt) Bool {
	return data.get(at) == 58 and (at + 1 == end or data.get(at + 1) == 32)
}

// Whether the byte at `at` starts a sequence entry: a dash followed by a space or the
// end.
fn dash_start(data &Bytes, at, end UInt) Bool {
	return data.get(at) == 45 and (at + 1 == end or data.get(at + 1) == 32)
}

// The offset of the first byte of line `pos` to `end` that is not a space.
fn first_nonspace(data &Bytes, pos, end UInt) UInt {
	var at UInt = pos
	while at < end and data.get(at) == 32 { at += 1 }
	return at
}

// Whether an anchor or alias name is open after byte `b`: one starts at a `&` or `*`
// that begins a word, and a blank ends it.
fn next_named(b UInt8, token, named Bool) Bool {
	if b == 32 { return false }
	if token { return b == 38 or b == 42 }

	return named
}

// The mapping-colon offset of the simple line bytes `start` to `end` (relative to the
// line start `pos`), -1 for none, or -2 when a byte makes the line not simple.
fn simple_colon(data &Bytes, pos, start, end UInt) Int {
	var colon = -1
	var at UInt = start

	// An anchor or alias name runs to a blank, so a colon inside one is no key colon.
	var named = false
	var token = true

	while at < end {
		b := data.get(at)
		if complex_byte(b) { return -2 }

		if (
			b == 58 and colon < 0 and not named
			and (at + 1 == end or data.get(at + 1) == 32)
		) {
			colon = col_of(at - pos)
		}
		named = next_named(b, token, named)
		token = b == 32
		at += 1
	}

	return colon
}

// Appends the facts of the line at bytes `pos` to `end` of the document.
fn classify_line(var context &Context, data &Bytes, pos, end UInt) Void {
	at := first_nonspace(data, pos, end)
	var simple = at < end and data.get(at) != 63
	var colon = -1
	if simple { colon = simple_colon(data, pos, at, end) }

	if colon == -2 {
		simple = false
		colon = -1
	}

	if simple and data.get(end - 1) == 32 { simple = false }
	context.simple.append(simple)
	context.blank.append(at == end)
	context.dash.append(simple and dash_start(data, at, end))
	context.ind.append(col_of(at - pos))
	context.col.append(colon)
}

// Fills the per-line facts for `context.lines` from the bytes of the document they were
// split from.
export fn classify(var context &Context, data &Bytes) Void {
	context.simple = []
	context.blank = []
	context.dash = []
	context.ind = []
	context.col = []

	total := data.length()
	var pos UInt = 0

	while context.simple.length() < context.lines.length() {
		end := data.index_of_byte(10, pos) or total
		classify_line(context, data, pos, end)
		pos = end + 1
	}
}

// Advances past blank lines and comment-only lines.
export fn skip(var context &Context) Void {
	while context.index < context.lines.length() {
		if context.blank[context.index] {
			context.index += 1
			continue
		}

		if context.simple[context.index] { break }

		line := blank_trim_start(context.lines[context.index])
		if line != "" and not line.starts_with("#") { break }

		context.index += 1
	}
}
