// Line heads for the YAML parser: how a block line splits into an entry, a key and a
// value, how compact `- ` and `? ` entries are rewritten into virtual lines, and how a
// stream and its documents open and close. Nothing here builds values.

import (
	count_of from "@std/internal/c/int.ms",
	utf8_width from "@std/internal/text/utf8.ms",
	Context,
	Flow,
	NO_ROW,
	blank_trim_start,
	blank_trim_start_view,
	blank_trim_view,
	col_of,
	collection_key,
	count,
	cursor_position,
	invalid,
	source_column,
	source_line,
	yaml_invalid,
	yaml_unsupported from "@std/internal/yaml/base.ms",
	NodeProps, Slot from "@std/internal/yaml/block_text.ms",
	byte_at_scalar, plain_key_may_start, quoted from "@std/internal/yaml/scalar.ms",
	boundary,
	classify,
	document_marker,
	explicit_key,
	indent,
	indentation,
	indicator,
	inline_start,
	sequence,
	skip,
	uncomment from "@std/internal/yaml/scan.ms",
)

export fn pad(width Int) String {
	return "".pad_start(count_of(width), " ")
}

// The facts about one `- ` entry of a block sequence line.
export type SeqHead {
	found, fast, compact Bool = false
	line, item String = ""
	column Int = 0
	// Columns of the nested sequence levels opened by consecutive compact `- `
	// indicators.
	chain List[UInt] = []
}

// Columns of the nested sequence levels opened by consecutive compact `- ` indicators.
fn nested_columns(line &String, base Int) List[UInt] {
	chars := line.split("")
	var columns List[UInt] = []
	var marker UInt = count_of(base)

	while chars.get_or(marker, "") == "-" {
		var next UInt = marker + 1
		while chars.get_or(next, "") == " " { next += 1 }
		if next == marker + 1 or chars.get_or(next, "") != "-" { break }

		after := chars.get_or(next + 1, "")
		if after != "" and after != " " and after != "\t" { break }

		columns.append(next)
		marker = next
	}

	return columns
}

// The facts about the entry whose line is `line` and whose text after the indicator is
// `item`. Only a compact entry needs the line itself.
fn seq_head(line &String, item String, fast, compact Bool, base Int) SeqHead {
	var chain List[UInt] = []
	if item.starts_with("-") { chain = nested_columns(line, base) }

	column := col_of(line.scalar_length() - item.scalar_length()) + 1
	return SeqHead(
		found: true, fast: fast, compact: compact, column: column,
		line: if compact { line.clone() } else { "" }, item: item, chain: chain
	)
}

fn fast_seq_head(context &Context, base Int) SeqHead {
	line_indent := context.ind[context.index]
	if line_indent != base or not context.dash[context.index] { return SeqHead() }

	line := context.lines[context.index]
	item := blank_trim_start_view(line.view(count_of(line_indent + 1), line.length())).clone()
	compact := (context.col[context.index] >= 0 or sequence(item) or explicit_key(item))
	return seq_head(line, item, true, compact, base)
}

fn slow_seq_head(context &Context, base Int) SeqHead! {
	line := uncomment(context.lines[context.index])
	line_indent := indentation(context, line)?
	if line_indent < base { return ok(SeqHead()) }

	trimmed := blank_trim_start_view(line)
	if line_indent != base or not sequence(trimmed) { return ok(SeqHead()) }

	after := trimmed.view(1, trimmed.length())
	item := blank_trim_start_view(after).clone()
	compact := (
		sequence(item) or explicit_key(item) or boundary(item, colon: true) != null
	)

	// A tab cannot indent a nested sequence: `-<tab>- x` is invalid.
	gap := after.view(0, after.length() - item.length())
	if gap.contains("\t") and sequence(item) {
		return error(invalid(context, "a tab cannot indent a nested sequence"))
	}

	return ok(seq_head(line, item, false, compact, base))
}

// The next `- ` entry at column `base`, or a head that is not found.
export fn sequence_head(var context &Context, base Int) SeqHead! {
	skip(context)
	if context.index >= context.lines.length() { return ok(SeqHead()) }
	if context.simple[context.index] { return ok(fast_seq_head(context, base)) }

	return slow_seq_head(context, base)
}

// Counts the levels a run of compact sequence indicators (`- - x`) opens and rewrites
// the line once, keeping its comments in the virtual line so plain continuation can see
// them.
export fn chain_open(var context &Context, chain &List[UInt], depth UInt) Void! {
	var level UInt = 1

	while level <= chain.length() {
		count(context, depth + level)?
		level += 1
	}

	innermost := chain[chain.length() - 1]
	raw := context.lines[context.index].clone()
	context.simple.set(context.index, false)
	context.lines.set(
		context.index, pad(col_of(innermost)).concat(raw.slice(innermost, raw.length()))
	)
}

// Moves the diagnostic column of the current line by `shift`.
fn note_shift(var context &Context, shift Int) Void {
	if shift == 0 { return }

	if context.shift_row != context.index {
		context.shift_row = context.index
		context.shift_column = 0
	}

	context.shift_column -= shift
}

// Updates the per-line facts of a simple line whose entry moves to `column`.
fn move_facts(var context &Context, item &String, column, shift Int) Void {
	if context.col[context.index] >= 0 {
		context.col.set(context.index, context.col[context.index] + shift)
	}
	context.ind.set(context.index, column)
	context.dash.set(context.index, sequence(item))
	if item.scalar_at(0, default: 0) == 63 { context.simple.set(context.index, false) }
}

// Treats a compact mapping or sequence as a virtual indented first line. Its column
// follows the indicator, so extra spaces move the nested base. Returns that column.
export fn compact_open(var context &Context, head &SeqHead, base Int) Int {
	marker := blank_trim_start(head.line).slice(1, blank_trim_start(head.line).length())
	var gap = indent(marker)
	if gap == 0 { gap = 1 }

	column := base + 1 + gap
	shift := column - col_of(head.line.scalar_length() - head.item.scalar_length())
	note_shift(context, shift)
	if head.fast { move_facts(context, head.item, column, shift) }

	var rewritten = pad(column).concat(head.item)

	if not head.fast {
		raw := context.lines[context.index]
		rewritten = rewritten.concat(raw.slice(head.line.length(), raw.length()))
	}

	context.lines.set(context.index, rewritten)
	return column
}

// How a block collection or scalar starts, from its first line.
export type BlockLead {
	first String = ""
	sequence, colon Bool = false
}

export fn block_lead(context &Context) BlockLead! {
	var lead = BlockLead()

	if context.simple[context.index] {
		lead.sequence = context.dash[context.index]
		lead.colon = not lead.sequence and context.col[context.index] >= 0
	} else {
		lead.first = blank_trim_start(uncomment(context.lines[context.index]))
		lead.sequence = sequence(lead.first)
		lead.colon = (
			not lead.sequence
			and (
				boundary(lead.first, colon: true) != null or indicator(lead.first, 63)
			)
		)
	}

	if (
		context.split_line != NO_ROW and context.index == context.split_line + 1
		and (lead.sequence or lead.colon)
	) {
		return error(invalid(
			context, "block collection must start after the document marker line"
		))
	}

	return ok(lead)
}

// One `key: value` line of a block mapping split into its key text and value text.
export type MappingHead {
	found Bool = false
	indent Int = 0
	name, text String = ""
	column Int = 1
}

fn fast_mapping_head(context &Context, base Int) MappingHead {
	line_indent := context.ind[context.index]
	colon_col := context.col[context.index]
	if line_indent != base or context.dash[context.index] or colon_col < 0 {
		return MappingHead()
	}

	colon := count_of(colon_col)
	raw := context.lines[context.index]
	text := blank_trim_start_view(raw.view(colon + 1, raw.length())).clone()
	column := col_of(raw.length() - text.length()) + 1
	return MappingHead(
		found: true, indent: line_indent, text: text, column: column,
		name: blank_trim_view(raw.view(count_of(line_indent), colon)).clone()
	)
}

fn slow_mapping_head(context &Context, base Int) MappingHead! {
	line := uncomment(context.lines[context.index])
	line_indent := indentation(context, line)?
	content := blank_trim_start_view(line)
	if line_indent != base or sequence(content) { return ok(MappingHead()) }

	colon := boundary(content, colon: true)
	if colon == null { return ok(MappingHead()) }

	text := blank_trim_start_view(content.view(colon + 1, content.length())).clone()
	column := col_of(line.scalar_length() - text.scalar_length()) + 1
	return ok(MappingHead(
		found: true, indent: line_indent, text: text, column: column,
		name: blank_trim_view(content.view(0, colon)).clone()
	))
}

// The `key: value` line at `context.index` when it is at column `base`.
export fn mapping_head(context &Context, base Int) MappingHead! {
	if context.simple[context.index] { return ok(fast_mapping_head(context, base)) }
	return slow_mapping_head(context, base)
}

// Whether the line at `context.index` is an explicit `?` key or `:` value at `base`.
export fn explicit_at(context &Context, base Int) Bool {
	row := context.lines[context.index]
	marker := blank_trim_start_view(row)
	return indent(row) == base and (indicator(marker, 63) or indicator(marker, 58))
}

// A mapping key with its node properties removed.
type KeyProps {
	name, anchor String
	start Int
	had Bool
}

// The offset of the first scalar of `name` that is a space or tab, or its length.
fn word_end(name &String) UInt {
	var at UInt = 0

	while at < name.scalar_length() {
		ch := name.scalar_at(at, default: 0)
		if ch == 32 or ch == 9 { break }

		at += 1
	}

	return at
}

// Removes the node properties before a key: a tag is dropped, an anchor names the key.
fn key_props(text &String) KeyProps {
	var props = KeyProps(
		name: text.clone(), anchor: "", start: text.scalar_at(0, default: 0), had: false
	)

	while props.start == 33 or props.start == 38 {
		cut := byte_at_scalar(props.name, word_end(props.name))
		if props.start == 38 { props.anchor = props.name.slice(1, cut) }
		props.name = blank_trim_start(props.name.slice(cut, props.name.length()))
		props.start = props.name.scalar_at(0, default: 0)
		props.had = true
	}

	return props
}

// A block mapping key: its text, the anchor it names and how to resolve it.
export type KeyHead {
	name, anchor String
	// The name is an alias, not yet resolved to the scalar it stands for.
	alias, quoted Bool
}

// The decoded text of the quoted key `name`, which sits on the line at `context.index`.
fn quoted_key(context &Context, name &String, line_indent Int) String! {
	var flow = Flow(
		text: name.clone(), pos: 0, line: source_line(context, context.index),
		column: source_column(context, context.index, line_indent + 1), delimited: false
	)
	text := quoted(flow)?
	if flow.pos != flow.text.length() {
		return error(invalid(context, "invalid quoted key"))
	}

	return ok(text)
}

fn quoted_head(context &Context, name, anchor &String, indent Int) KeyHead! {
	text := quoted_key(context, name, indent)?
	return ok(KeyHead(name: text, anchor: anchor.clone(), alias: false, quoted: true))
}

// An alias key names the scalar it stands for, which the caller resolves.
fn alias_head(context &Context, name, anchor &String, had Bool) KeyHead! {
	if had { return error(invalid(context, "an alias cannot have node properties")) }
	return ok(KeyHead(
		name: name.slice(1, name.length()), anchor: anchor.clone(), alias: true,
		quoted: false
	))
}

fn plain_head(context &Context, name, anchor &String) KeyHead! {
	start := name.scalar_at(0, default: 0)
	if name != "" and (not plain_key_may_start(name) or start == 124 or start == 62) {
		return error(invalid(
			context, "a plain mapping key cannot start with an indicator character"
		))
	}

	return ok(
		KeyHead(
			name: name.clone(), anchor: anchor.clone(), alias: false, quoted: false
		)
	)
}

// The key `name` with its node properties already removed, and the anchor among them.
fn key_kind(context &Context, name, anchor &String, had Bool, indent Int) KeyHead! {
	start := name.scalar_at(0, default: 0)
	if start == 34 or start == 39 { return quoted_head(context, name, anchor, indent) }
	if start == 91 or start == 123 {
		return error(collection_key(source_line(context, context.index)))
	}
	if start == 42 { return alias_head(context, name, anchor, had) }

	return plain_head(context, name, anchor)
}

// Splits the key text of a block mapping line into its name, anchor and kind.
export fn key_head(context &Context, head &MappingHead) KeyHead! {
	start := head.name.scalar_at(0, default: 0)
	if start != 33 and start != 38 {
		return key_kind(context, head.name, "", false, head.indent)
	}

	props := key_props(head.name)
	return key_kind(context, props.name, props.anchor, props.had, head.indent)
}

// The text of a `? key` or `: value` line after its indicator, and where it starts.
export type ExplicitPart {
	found, collection Bool = false
	text String = ""
	column Int = 0
}

// The key text of an explicit `? key` line at `context.index`, not found for a line
// that starts with `:`.
export fn explicit_key_part(context &Context) ExplicitPart! {
	start := context.lines[context.index]
	lead := blank_trim_start_view(start)
	if lead.scalar_at(0, default: 0) != 63 { return ok(ExplicitPart()) }

	rest := blank_trim_start(lead.slice(1, lead.length()))
	column := col_of(start.scalar_length() - rest.scalar_length()) + 1
	text := uncomment(rest)
	if sequence(text) or (text != "" and boundary(text, colon: true) != null) {
		return error(collection_key(source_line(context, context.index)))
	}

	return ok(ExplicitPart(found: true, text: text, column: column))
}

// The value text of an explicit `: value` line at column `base`, with whether a
// collection starts on the indicator's line, as in `: - one`.
export fn explicit_value_part(context &Context, base Int) ExplicitPart {
	if context.index >= context.lines.length() { return ExplicitPart() }

	row := context.lines[context.index]
	lead := blank_trim_start_view(row)
	if indent(row) != base or not indicator(lead, 58) { return ExplicitPart() }

	rest := blank_trim_start(lead.slice(1, lead.length()))
	text := uncomment(rest)
	return ExplicitPart(
		found: true,
		column: col_of(row.scalar_length() - rest.scalar_length()) + 1,
		collection: sequence(text) or (
			text != "" and boundary(text, colon: true) != null
		),
		text: text,
	)
}

// Rewrites an explicit value line whose collection starts after the indicator as a
// virtual line at that column, and returns the column.
export fn explicit_rewrite(var context &Context, part &ExplicitPart) Int {
	context.simple.set(context.index, false)

	content := part.column - 1
	context.lines.set(context.index, pad(content).concat(part.text))
	return content
}

// Whether a line at `next_indent` is nested under a node whose parent sits at `parent`:
// indented past it, or a sequence at the parent's own column under a mapping key.
fn nests(next_indent, parent Int, content &String, slot &Slot) Bool {
	if next_indent > parent { return true }
	return slot.indentless and next_indent == parent and sequence(content)
}

// Whether `content`, the line after a node, starts a second line of properties for it.
fn repeats_properties(props &NodeProps, content &String) Bool {
	lead := content.scalar_at(0, default: 0)
	if (props.anchor == "" or lead != 38) and (not props.tagged or lead != 33) {
		return false
	}

	return boundary(content, colon: true) == null
}

// The indentation of the block that follows a node with no content of its own on the
// line, or -1 when none does. Properties on a line of their own bind the node after
// them, which only has to be indented past the parent.
export fn nested_indent(var context &Context, props &NodeProps, slot &Slot) Int! {
	skip(context)
	if context.index >= context.lines.length() { return ok(-1) }

	line := uncomment(context.lines[context.index])
	next_indent := indentation(context, line)?
	content := blank_trim_start(line)
	if not nests(next_indent, slot.block_base or slot.base, content, slot) {
		return ok(-1)
	}
	if repeats_properties(props, content) {
		return error(invalid(context, "a node cannot have properties on two lines"))
	}

	return ok(next_indent)
}

fn at_directive(context &Context) Bool {
	return (
		context.index < context.lines.length()
		and context.lines[context.index].starts_with("%")
	)
}

fn version_directive(
	context &Context, words &List[String], seen Bool, line UInt
) Void! {
	if seen { return error(invalid(context, "duplicate %YAML directive")) }

	var parts List[String] = []
	if words.length() == 2 { parts = words[1].split(".").clone() }
	if (
		parts.length() != 2 or (parts[0].parse_int() == null)
		or (parts[1].parse_int() == null)
	) {
		return error(invalid(context, "invalid %YAML directive"))
	}
	if parts[0] != "1" {
		return error(yaml_unsupported(
			line: line, reason: "only YAML 1.x documents are supported"
		))
	}
}

// Whether `handle` is `!`, `!!` or a named handle `!name!`.
fn tag_handle(handle &String) Bool {
	return (
		handle == "!" or handle == "!!"
		or (handle.length() > 2 and handle.starts_with("!") and handle.ends_with("!"))
	)
}

fn tag_directive(var context &Context, words &List[String]) Void! {
	if words.length() != 3 { return error(invalid(context, "invalid %TAG directive")) }

	handle := words[1]
	if not tag_handle(handle) { return error(invalid(context, "invalid %TAG handle")) }
	if context.tag_handles.contains(handle) {
		return error(invalid(context, "duplicate %TAG directive"))
	}

	context.tag_handles.add(handle.clone(), words[2].clone())
}

// Reads the directive lines before a document. `%YAML` accepts any 1.x version (the
// spec asks a 1.2 parser to read it with a warning), `%TAG` declares a tag handle
// prefix, and an unknown directive is ignored.
fn directives(var context &Context) Void! {
	var seen_version = false

	while at_directive(context) {
		words := uncomment(context.lines[context.index]).replace(
			"\t", " "
		).split(" ").filter(word => (word != ""))
		line := source_line(context, context.index)

		if words[0] == "%YAML" {
			version_directive(context, words, seen_version, line)?
			seen_version = true
		} else if words[0] == "%TAG" {
			tag_directive(context, words)?
		}

		context.index += 1
		skip(context)
	}
}

// Rejects a control character other than tab, line feed and NEL.
fn check_controls(text &String) Void! {
	var at UInt = 0
	limit := text.length()

	while at < limit {
		code := text.scalar_at(at, default: 0)

		if (
			(code < 32 and code != 9 and code != 10)
			or (code >= 127 and code <= 159 and code != 133)
		) {
			position := cursor_position(text, at, 1, 1)
			return error(yaml_invalid(
				line: position.line, column: position.column,
				reason: "invalid control character"
			))
		}

		at += utf8_width(code)
	}
}

// The parser context of the stream `text`: line endings normalized, a byte order mark
// dropped and per-line facts classified.
export fn open_text(text &String, max_depth, max_values UInt?) Context! {
	var normalized = text.replace("\r\n", "\n").replace("\r", "\n")
	if normalized.starts_with("\u{feff}") {
		normalized = normalized.slice(3, normalized.length())
	}
	check_controls(normalized)?

	var context = Context(
		lines: normalized.split("\n").clone(), final_break: normalized.ends_with("\n"),
		index: 0, max_depth: max_depth, max_values: max_values, values: 0,
		sizes: Map[String, UInt](), simple: [], blank: [], dash: [], ind: [], col: []
	)

	// split's synthetic terminal empty line is not scalar content.
	if normalized.ends_with("\n") { context.lines.remove(context.lines.length() - 1) }
	classify(context, normalized.to_bytes())
	skip(context)
	return ok(context)
}

// Splits content after a `--- ` marker onto a line of its own.
fn split_inline_start(var context &Context) Void {
	if context.index >= context.lines.length() { return }
	if not inline_start(context.lines[context.index]) { return }

	line := context.lines[context.index]
	rest := line.slice(4, line.length())
	if blank_trim_view(rest).starts_with("#") { return }

	context.split_line = context.index
	context.lines.splice(context.index, 1, ["---", rest])
	classify(context, context.lines.join("\n").to_bytes())
}

// Whether the current line is the marker text `marker` once its comment is removed.
fn at_marker(context &Context, marker &String) Bool {
	return (
		context.index < context.lines.length()
		and uncomment(context.lines[context.index]) == marker
	)
}

// Reads the directives and `---` marker that open a document, and reports whether a
// marker was present. Anchors and the value budget belong to a single document.
export fn open_document(var context &Context) Bool! {
	context.sizes = Map[String, UInt]()
	context.tag_handles = Map[String, String]()
	context.values = 0
	context.explicit_end = false
	context.absent_document = false

	if at_directive(context) {
		directives(context)?

		starts := (
			at_marker(context, "---")
			or (
				context.index < context.lines.length()
				and inline_start(context.lines[context.index])
			)
		)
		if not starts {
			return error(invalid(context, "directive requires document start"))
		}
	}

	// Content after the marker on the same line starts the document body.
	split_inline_start(context)
	if not at_marker(context, "---") { return ok(false) }

	context.index += 1
	skip(context)
	return ok(true)
}

// Whether the document has content before its end marker.
export fn has_body(context &Context) Bool {
	return (
		context.index < context.lines.length() and not at_marker(context, "...")
		and not document_marker(context.lines[context.index])
	)
}

// Reads the optional `...` marker that ends a document.
export fn close_document(var context &Context, marked, body Bool) Void {
	skip(context)
	context.absent_document = not marked and not body

	if at_marker(context, "...") {
		context.index += 1
		context.explicit_end = true
		skip(context)
	}
}

// Whether the line after a document starts the next one.
export fn next_starts(context &Context) Bool {
	line := uncomment(context.lines[context.index])
	return (
		context.explicit_end or line == "---"
		or inline_start(context.lines[context.index])
	)
}
